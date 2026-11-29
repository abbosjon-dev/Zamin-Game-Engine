// The networking layer (Network/, docs/Networking.md): the codec's bounds (and a fuzz of every decoder), the
// reliable channel under a hostile link conditioner, fragmentation, the handshake's rejections, rate limits,
// reconnect with session resume, and the session on top: snapshot replication with delta compression and
// interest, prediction and reconciliation, RPCs (C++ and graph) with their validation, replicated graph variables
// and the graph format 7 migration. Everything runs in-process over a LoopbackNetwork on a manual clock.
#include "TestAssertions.h"
#include "Zamin/Network/Net.h"
#include "Zamin/Network/NetCodec.h"
#include "Zamin/Network/NetConnection.h"
#include "Zamin/Network/NetCrypto.h"
#include "Zamin/Network/NetSession.h"
#include "Zamin/Network/NetSocket.h"
#include "Zamin/Network/NetTransport.h"
#include "Zamin/Project/Project.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scene/Scene.h"
#include "Zamin/Scripting/ScriptEngine.h"
#include "Zamin/Scripting/ScriptableEntity.h"
#include "Zamin/Scripting/Visual/VisualGraph.h"
#include "Zamin/Scripting/Visual/VisualGraphBytecode.h"
#include "Zamin/Scripting/Visual/VisualGraphHost.h"
#include "Zamin/Utils/FileSystem.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <set>
#include <memory>
#include <random>

using namespace Zamin;
using namespace Zamin::Net;

namespace {
    // A manual clock for the transport (Net::Now) for the length of a test.
    struct Clock
    {
        double T = 1000.0;
        Clock() { SetTimeSource([this] { return T; }); }
        ~Clock() { SetTimeSource({}); }
    };

    TransportSettings Settings(uint32_t maxClients = 8)
    {
        TransportSettings s;
        s.ProjectId = 0x5A4D;
        s.MaxClients = maxClients;
        s.TimeoutSeconds = 2.0;
        s.HandshakeSeconds = 1.0;
        s.ResumeSeconds = 5.0;
        return s;
    }

    std::vector<uint8_t> Bytes(size_t size, uint32_t seed)
    {
        std::vector<uint8_t> v(size);
        for (size_t i = 0; i < size; ++i) v[i] = uint8_t((i * 131 + seed * 17) ^ (seed >> 3));
        // The message's id in its first bytes (order checks).
        for (size_t i = 0; i < 4 && i < size; ++i) v[i] = uint8_t(seed >> (8 * i));
        return v;
    }
    uint32_t IdOf(const std::vector<uint8_t>& v) { return v.size() < 4 ? 0 : uint32_t(v[0]) | uint32_t(v[1]) << 8 | uint32_t(v[2]) << 16 | uint32_t(v[3]) << 24; }

    // A server and clients on one loopback network, run frame by frame.
    struct Link
    {
        Clock clock;
        std::shared_ptr<LoopbackNetwork> net = LoopbackNetwork::Create();
        ServerTransport server;
        std::vector<std::unique_ptr<ClientTransport>> clients;
        std::vector<TransportEvent> serverEvents;
        std::vector<std::vector<TransportEvent>> clientEvents;
        explicit Link(const TransportSettings& s = Settings(), const ConditionerSettings& c = {})
        {
            std::unique_ptr<Socket> socket = net->Open(7000);
            if (c.Enabled) socket = std::make_unique<LinkConditioner>(std::move(socket), c);
            server.Start(std::move(socket), s);
        }
        ClientTransport& Add(const TransportSettings& s = Settings(), const ConditionerSettings& c = {}, uint32_t resumeId = 0, const Crypto::Key& token = {})
        {
            std::unique_ptr<Socket> socket = net->Open();
            if (c.Enabled) socket = std::make_unique<LinkConditioner>(std::move(socket), c);
            clients.push_back(std::make_unique<ClientTransport>());
            clientEvents.emplace_back();
            clients.back()->Connect(std::move(socket), Address::Loopback(7000), s, resumeId, token);
            return *clients.back();
        }
        void Step(int frames = 1, double dt = 1.0 / 60.0)
        {
            for (int f = 0; f < frames; ++f)
            {
                clock.T += dt;
                for (size_t i = 0; i < clients.size(); ++i)
                {
                    clients[i]->Update(clock.T);
                    for (TransportEvent e; clients[i]->Poll(e);) clientEvents[i].push_back(std::move(e));
                    clients[i]->Flush(clock.T);
                }
                server.Update(clock.T);
                for (TransportEvent e; server.Poll(e);) serverEvents.push_back(std::move(e));
                server.Flush(clock.T);
            }
        }
        size_t Count(TransportEvent::Kind kind) const
        {
            return size_t(std::count_if(serverEvents.begin(), serverEvents.end(), [&](const TransportEvent& e) { return e.Type == kind; }));
        }
    };
}

// ------------------------------------------------------------------ codec
TEST(NetCodecRoundTripsAndRefusesWhatIsOutOfBounds)
{
    Writer w;
    w.U8(7);
    w.U16(0xBEEF);
    w.U32(0xDEADBEEF);
    w.U64(0x0123456789ABCDEFull);
    w.VarU(0);
    w.VarU(127);
    w.VarU(128);
    w.VarU(UINT64_MAX);
    w.VarI(-1);
    w.VarI(INT64_MIN);
    w.F32(1.5f);
    w.F64(-2.25);
    w.String("hello");
    Reader r(w.Data());
    CHECK(r.U8() == 7 && r.U16() == 0xBEEF && r.U32() == 0xDEADBEEF && r.U64() == 0x0123456789ABCDEFull);
    CHECK(r.VarU() == 0 && r.VarU() == 127 && r.VarU() == 128 && r.VarU() == UINT64_MAX);
    CHECK(r.VarI() == -1 && r.VarI() == INT64_MIN && r.F32() == 1.5f && r.F64() == -2.25 && r.String(16) == "hello" && r.AtEnd());
    // Short buffers, over-long strings and varints, non-finite floats: the reader fails and stays failed.
    Reader shortRead(w.Data().data(), 2);
    CHECK(shortRead.U8() == 7 && shortRead.U16() == 0 && !shortRead.Ok() && shortRead.U8() == 0);
    Writer s;
    s.String("too long");
    Reader limited(s.Data());
    CHECK(limited.String(4).empty() && !limited.Ok());
    const uint8_t overlong[] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01 };
    Reader v(overlong, sizeof(overlong));
    v.VarU();
    CHECK(!v.Ok());
    Writer big;
    big.VarU(1ull << 40);
    Reader narrow(big.Data());
    narrow.VarU(32);
    CHECK(!narrow.Ok());
    Writer nan;
    nan.F32(std::numeric_limits<float>::quiet_NaN());
    Reader nanRead(nan.Data());
    nanRead.F32();
    CHECK(!nanRead.Ok());
    // Script values: every kind round-trips; limits hold both ways.
    nlohmann::json value = { { "n", 3 }, { "d", 2.5 }, { "s", "x" }, { "b", true }, { "z", nullptr }, { "a", { 1, 2, { { "k", -4 } } } } };
    Writer vw;
    CHECK(EncodeValue(vw, value));
    Reader vr(vw.Data());
    nlohmann::json back;
    CHECK(DecodeValue(vr, back) && back == value && vr.AtEnd());
    nlohmann::json deep = 1;
    for (int i = 0; i < 12; ++i) deep = nlohmann::json::array({ deep });
    Writer dw;
    std::string why;
    CHECK(!EncodeValue(dw, deep, &why) && dw.Size() == 0 && why.find("deep") != std::string::npos);
    CHECK(!EncodeValue(dw, std::numeric_limits<double>::infinity(), &why));
    // A hand-made value nested too deeply / a repeated key / an unknown tag fail to decode.
    std::vector<uint8_t> nested(40, uint8_t(6));
    for (size_t i = 1; i < nested.size(); i += 2) nested[i] = 1;
    Reader nr(nested);
    nlohmann::json out;
    CHECK(!DecodeValue(nr, out));
    const uint8_t dup[] = { 7, 2, 1, 'k', 0, 1, 'k', 0 };
    Reader dr(dup, sizeof(dup));
    CHECK(!DecodeValue(dr, out));
    const uint8_t tag[] = { 42 };
    Reader tr(tag, 1);
    CHECK(!DecodeValue(tr, out));
}

TEST(NetDecodersSurviveRandomAndMutatedInput)
{
    // 20000 random and mutated buffers through every decoder: nothing reads out of bounds (run under ASan in the
    // sanitizer job), crashes or loops; valid input still decodes after the storm.
    std::mt19937 random(1234);
    Writer good;
    EncodeValue(good, nlohmann::json{ { "list", { 1, 2.5, "three", { { "x", false } } } } });
    Clock clock;
    Connection conn(0x1234, clock.T);
    std::vector<Message> delivered;
    size_t decoded = 0;
    for (int i = 0; i < 20000; ++i)
    {
        std::vector<uint8_t> data;
        if (i % 2)
        {
            data = good.Data();
            for (int m = 0; m < 1 + int(random() % 4); ++m) data[random() % data.size()] = uint8_t(random());
            if (random() % 3 == 0) data.resize(random() % data.size());
        }
        else
        {
            data.resize(random() % 1300);
            for (auto& b : data) b = uint8_t(random());
            if (data.size() > 12 && i % 4 == 0)
            {
                // Plausible data packets: the right magic, type and key, random after them.
                data[0] = 0x5A;
                data[1] = 0x4D;
                data[2] = uint8_t(PacketType::Data);
                for (int k = 0; k < 8; ++k) data[3 + size_t(k)] = uint8_t(0x1234ull >> (8 * k));
            }
        }
        Reader r(data);
        nlohmann::json value;
        if (DecodeValue(r, value)) ++decoded;
        conn.ReadPacket(clock.T, data.data(), data.size(), delivered);
        CHECK(delivered.size() < 100000);
        delivered.clear();
    }
    Reader r(good.Data());
    nlohmann::json value;
    CHECK(DecodeValue(r, value) && value["list"][2] == "three");
    CHECK(conn.GetStats().MalformedPackets > 1000);
    // A server fed random datagrams from strangers answers none of them with state, and still serves.
    Link link;
    auto stranger = link.net->Open(7100);
    for (int i = 0; i < 3000; ++i)
    {
        std::vector<uint8_t> data(random() % 400);
        for (auto& b : data) b = uint8_t(random());
        if (data.size() > 3 && i % 2)
        {
            data[0] = 0x5A;
            data[1] = 0x4D;
            data[2] = uint8_t(1 + random() % 7);
        }
        stranger->Send(Address::Loopback(7000), data.data(), data.size());
        if (i % 100 == 0) link.Step();
    }
    link.Step();
    CHECK(link.server.GetClientCount() == 0 && link.server.GetCounters().BadDatagrams > 1000);
    link.Add();
    link.Step(30);
    CHECK(link.server.GetClientCount() == 1 && link.clients[0]->IsConnected());
}

// ------------------------------------------------------------------ reliability
TEST(NetReliableMessagesArriveExactlyOnceInOrderUnderLossReorderAndDuplication)
{
    ConditionerSettings bad;
    bad.Enabled = true;
    bad.LatencyMs = 40;
    bad.JitterMs = 15;
    bad.LossPercent = 20;
    bad.DuplicatePercent = 10;
    bad.ReorderPercent = 10;
    bad.Seed = 7;
    ConditionerSettings bad2 = bad;
    bad2.Seed = 99;
    Link link(Settings(), bad);
    auto& client = link.Add(Settings(), bad2);
    link.Step(120);
    CHECK(client.IsConnected() && link.server.GetClientCount() == 1);
    const uint32_t id = client.GetClientId();
    // 600 reliable messages each way, sizes 4 B .. 3.5 KB (fragmented), queued a few a frame, and unreliable ones
    // between them.
    std::vector<uint32_t> toServer, toClient;
    uint32_t sent = 0, unreliableSent = 0;
    for (int frame = 0; frame < 2400; ++frame)
    {
        if (sent < 600 && frame % 2 == 0)
            for (int k = 0; k < 3 && sent < 600; ++k, ++sent)
            {
                const size_t size = 4 + (sent * 97) % (sent % 10 == 0 ? 3500 : 300);
                CHECK(client.Send(Bytes(size, sent + 1), true));
                CHECK(link.server.Send(id, Bytes(size, sent + 1), true));
            }
        if (frame % 5 == 0 && unreliableSent < 200)
        {
            client.Send(Bytes(16, 900000 + unreliableSent), false);
            ++unreliableSent;
        }
        link.Step();
        for (auto& e : link.serverEvents)
            if (e.Type == TransportEvent::Kind::Message && e.Payload.Reliable) toServer.push_back(IdOf(e.Payload.Data));
        link.serverEvents.clear();
        for (auto& e : link.clientEvents[0])
            if (e.Type == TransportEvent::Kind::Message && e.Payload.Reliable) toClient.push_back(IdOf(e.Payload.Data));
        link.clientEvents[0].clear();
    }
    std::vector<uint32_t> expected(600);
    for (uint32_t i = 0; i < 600; ++i) expected[i] = i + 1;
    CHECK(toServer == expected);
    CHECK(toClient == expected);
    const auto stats = link.server.GetConnection(id)->GetStats();
    // The conditioner's duplicates never reach the connection: the replay window drops a counter seen already.
    CHECK(stats.ReliableResent > 50 && link.server.GetCounters().Replayed > 10 && client.GetCounters().Replayed > 10 && stats.LossPercent > 5 && stats.RttMs > 50);
    CHECK(link.server.GetCounters().AuthFailed == 0 && client.GetCounters().AuthFailed == 0);
    CHECK(client.GetConnection()->AllReliableAcked() && link.server.GetConnection(id)->AllReliableAcked());
}

TEST(NetFragmentationReassemblesUpToTheCapAndRefusesMore)
{
    Link link;
    auto& client = link.Add();
    link.Step(10);
    const uint32_t id = client.GetClientId();
    // 200 KB reliable and 20 KB unreliable messages arrive whole; one above the cap is refused at once.
    const auto large = Bytes(200 * 1024, 5), medium = Bytes(20 * 1024, 6);
    CHECK(link.server.Send(id, large, true));
    CHECK(link.server.Send(id, medium, false));
    CHECK(!link.server.Send(id, Bytes(Connection::MaxMessageSize + 1, 7), true));
    CHECK(!client.Send(std::vector<uint8_t>(), true));
    link.Step(30);
    std::vector<std::vector<uint8_t>> got;
    for (auto& e : link.clientEvents[0])
        if (e.Type == TransportEvent::Kind::Message) got.push_back(e.Payload.Data);
    CHECK(got.size() == 2 && std::count(got.begin(), got.end(), large) == 1 && std::count(got.begin(), got.end(), medium) == 1);
    // An unreliable fragment group with a lost piece is dropped after a second (never delivered half).
    Connection a(1, link.clock.T), b(1, link.clock.T);
    a.Send(Bytes(5000, 8), false);
    std::vector<uint8_t> packet;
    std::vector<Message> delivered;
    int n = 0;
    while (a.WritePacket(link.clock.T, packet))
        if (n++ != 2) b.ReadPacket(link.clock.T, packet.data(), packet.size(), delivered);
    CHECK(delivered.empty());
    a.WritePacket(link.clock.T + 2.0, packet);
    b.ReadPacket(link.clock.T + 2.0, packet.data(), packet.size(), delivered);
    CHECK(delivered.empty() && b.GetStats().FragmentsExpired == 1);
}

// ------------------------------------------------------------------ handshake
TEST(NetHandshakeRejectsWrongVersionProjectFullServerAndForgedChallenges)
{
    Link link(Settings(2));
    auto other = Settings();
    other.ProtocolVersion = 2;
    auto& wrongVersion = link.Add(other);
    other = Settings();
    other.ProjectId = 99;
    auto& wrongProject = link.Add(other);
    link.Step(20);
    CHECK(!wrongVersion.IsConnected() && wrongVersion.GetLastReason() == DisconnectReason::WrongVersion);
    CHECK(!wrongProject.IsConnected() && wrongProject.GetLastReason() == DisconnectReason::WrongProject);
    auto& a = link.Add();
    auto& b = link.Add();
    link.Step(20);
    auto& c = link.Add();
    link.Step(20);
    CHECK(a.IsConnected() && b.IsConnected() && !c.IsConnected() && c.GetLastReason() == DisconnectReason::ServerFull);
    CHECK(link.server.GetCounters().Denied[size_t(DisconnectReason::ServerFull)] >= 1);
    // A challenge response with a made-up token (the right layout and size) gets no answer and makes no state.
    auto spoof = link.net->Open(7200);
    Writer w;
    w.U16(PacketMagic);
    w.U8(uint8_t(PacketType::ChallengeResponse));
    w.U64(1);
    const Crypto::Key madeUp = Crypto::RandomKey(), someKey = Crypto::KeyPair::Generate().Public;
    w.Bytes(madeUp.data(), madeUp.size());
    w.U16(TransportVersion);
    w.U16(1);
    w.U64(Settings().ProjectId);
    w.Bytes(someKey.data(), someKey.size());
    w.Data().resize(w.Size() + 4 + 64 + Crypto::TagSize);
    const uint64_t bad = link.server.GetCounters().BadDatagrams;
    spoof->Send(Address::Loopback(7000), w.Data().data(), w.Size());
    link.Step();
    CHECK(link.server.GetCounters().BadDatagrams == bad + 1 && link.server.GetClientCount() == 2 && link.net->Pending(7200) == 0);
    // A connect request shorter than the padded size is ignored (no amplification).
    Writer small;
    small.U16(PacketMagic);
    small.U8(uint8_t(PacketType::ConnectRequest));
    small.U16(TransportVersion);
    spoof->Send(Address::Loopback(7000), small.Data().data(), small.Size());
    link.Step();
    CHECK(link.net->Pending(7200) == 0);
    // No server at all: the client gives up after HandshakeSeconds.
    ClientTransport lonely;
    lonely.Connect(link.net->Open(), Address::Loopback(7999), Settings());
    for (int i = 0; i < 90; ++i)
    {
        link.clock.T += 1.0 / 60.0;
        lonely.Update(link.clock.T);
    }
    TransportEvent e;
    CHECK(!lonely.IsConnected() && lonely.Poll(e) && e.Type == TransportEvent::Kind::Disconnected && e.Reason == DisconnectReason::HandshakeFailed);
    // A graceful goodbye frees the slot at once.
    a.Disconnect();
    link.Step(2);
    CHECK(link.server.GetClientCount() == 1 && link.Count(TransportEvent::Kind::Disconnected) == 1);
}

TEST(NetRateLimitsDropAndThenKickAFloodingClient)
{
    auto s = Settings();
    s.MaxPacketsPerSecond = 100;
    s.KickAfterSeconds = 1.0;
    s.TimeoutSeconds = 10;
    Link link(s);
    auto& client = link.Add(s);
    link.Step(10);
    CHECK(client.IsConnected());
    const uint32_t id = client.GetClientId();
    // 1000 small unreliable messages a second: each its own packet (Flush after each).
    for (int frame = 0; frame < 150 && link.server.HasClient(id); ++frame)
    {
        for (int k = 0; k < 17; ++k)
        {
            client.Send(Bytes(8, uint32_t(k)), false);
            client.Flush(link.clock.T);
        }
        link.Step();
    }
    CHECK(!link.server.HasClient(id) && link.server.GetCounters().RateLimited > 100);
    CHECK(std::any_of(link.serverEvents.begin(), link.serverEvents.end(), [](const TransportEvent& e) { return e.Reason == DisconnectReason::RateLimited; }));
}

TEST(NetReconnectResumesTheSessionAndExpiresItLater)
{
    Link link;
    auto& client = link.Add();
    link.Step(10);
    const uint32_t id = client.GetClientId();
    const Crypto::Key token = client.GetResumeSecret();
    CHECK(id && !Crypto::IsZero(token));
    // The cable is pulled: both sides time out; the server keeps the session for ResumeSeconds.
    const uint16_t port = client.GetSocket()->GetLocalAddress().Port;
    link.net->SetBlocked(port, true);
    link.Step(150);
    CHECK(!client.IsConnected() && client.GetLastReason() == DisconnectReason::Timeout && link.server.GetClientCount() == 0);
    auto lost = std::find_if(link.serverEvents.begin(), link.serverEvents.end(), [](const TransportEvent& e) { return e.Type == TransportEvent::Kind::Disconnected; });
    CHECK(lost != link.serverEvents.end() && lost->Resumable && lost->Reason == DisconnectReason::Timeout);
    link.net->SetBlocked(port, false);
    CHECK(client.Reconnect());
    link.Step(20);
    CHECK(client.IsConnected() && client.GetClientId() == id && link.server.GetCounters().Resumed == 1);
    auto back = std::find_if(link.serverEvents.begin(), link.serverEvents.end(), [](const TransportEvent& e) { return e.Type == TransportEvent::Kind::Connected && e.Resumed; });
    CHECK(back != link.serverEvents.end() && back->Client == id);
    // A new process (another socket) resumes with the saved id and token while the old connection still lives:
    // the old one is replaced, without a departure event.
    const Crypto::Key token2 = client.GetResumeSecret();
    CHECK(!Crypto::Equal(token, token2)); // every session derives its own
    link.serverEvents.clear();
    auto& restarted = link.Add(Settings(), {}, id, token2);
    link.Step(20);
    CHECK(restarted.IsConnected() && restarted.GetClientId() == id && link.server.GetClientCount() == 1);
    CHECK(link.Count(TransportEvent::Kind::Disconnected) == 0);
    link.Step(5);
    CHECK(!client.IsConnected() && client.GetLastReason() == DisconnectReason::Replaced);
    // A wrong secret (or the last session's, or another client's) is a new client; a session that does not come
    // back within ResumeSeconds expires.
    auto& stranger = link.Add(Settings(), {}, id, Crypto::RandomKey());
    auto& stale = link.Add(Settings(), {}, id, token);
    link.Step(20);
    CHECK(stranger.IsConnected() && stranger.GetClientId() != id && stale.IsConnected() && stale.GetClientId() != id);
    CHECK(link.server.GetCounters().ResumeRefused == 2 && restarted.IsConnected());
    link.net->SetBlocked(restarted.GetSocket()->GetLocalAddress().Port, true);
    link.serverEvents.clear();
    link.Step(150 + 6 * 60);
    CHECK(link.Count(TransportEvent::Kind::Expired) == 1);
}

// ------------------------------------------------------------------ security (transport version 2)
namespace {
    // A socket that records what goes through it (both ways) and may hold, change or drop what it sends: an
    // on-path observer / attacker in the tests.
    struct Tap final : Socket
    {
        std::unique_ptr<Socket> Inner;
        std::vector<std::vector<uint8_t>> Sent, Received;
        bool Hold = false;
        std::vector<std::pair<Address, std::vector<uint8_t>>> Held;
        std::function<void(std::vector<uint8_t>&)> Rewrite;
        explicit Tap(std::unique_ptr<Socket> inner) : Inner(std::move(inner)) {}
        bool Send(const Address& to, const uint8_t* data, size_t size) override
        {
            std::vector<uint8_t> packet(data, data + size);
            if (Rewrite) Rewrite(packet);
            Sent.push_back(packet);
            if (Hold)
            {
                Held.push_back({ to, std::move(packet) });
                return true;
            }
            return Inner->Send(to, packet.data(), packet.size());
        }
        bool Receive(Address& from, std::vector<uint8_t>& data) override
        {
            if (!Inner->Receive(from, data)) return false;
            Received.push_back(data);
            return true;
        }
        Address GetLocalAddress() const override { return Inner->GetLocalAddress(); }
        /// Sends raw bytes from this socket's address (an attacker injecting with the client's source).
        void Inject(const Address& to, const std::vector<uint8_t>& data) { Inner->Send(to, data.data(), data.size()); }
        std::vector<std::vector<uint8_t>> OfType(PacketType type) const
        {
            std::vector<std::vector<uint8_t>> out;
            for (const auto& p : Sent)
                if (p.size() > 3 && p[2] == uint8_t(type)) out.push_back(p);
            return out;
        }
    };

    bool Contains(const std::vector<uint8_t>& haystack, const uint8_t* needle, size_t size)
    {
        return std::search(haystack.begin(), haystack.end(), needle, needle + size) != haystack.end();
    }

    // A server and one client whose sockets are both tapped.
    struct TappedLink
    {
        Clock clock;
        std::shared_ptr<LoopbackNetwork> net = LoopbackNetwork::Create();
        ServerTransport server;
        ClientTransport client;
        Tap* serverTap = nullptr;
        Tap* clientTap = nullptr;
        std::vector<TransportEvent> serverEvents, clientEvents;
        explicit TappedLink(const TransportSettings& s = Settings(), const TransportSettings& c = Settings())
        {
            auto st = std::make_unique<Tap>(net->Open(7000));
            serverTap = st.get();
            server.Start(std::move(st), s);
            auto ct = std::make_unique<Tap>(net->Open());
            clientTap = ct.get();
            client.Connect(std::move(ct), Address::Loopback(7000), c);
        }
        void Step(int frames = 1)
        {
            for (int f = 0; f < frames; ++f)
            {
                clock.T += 1.0 / 60.0;
                client.Update(clock.T);
                for (TransportEvent e; client.Poll(e);) clientEvents.push_back(std::move(e));
                client.Flush(clock.T);
                server.Update(clock.T);
                for (TransportEvent e; server.Poll(e);) serverEvents.push_back(std::move(e));
                server.Flush(clock.T);
            }
        }
        size_t Messages(const std::vector<TransportEvent>& events) const
        {
            return size_t(std::count_if(events.begin(), events.end(), [](const TransportEvent& e) { return e.Type == TransportEvent::Kind::Message; }));
        }
    };
}

TEST(NetCryptoSealsAgreesAndKeepsAReplayWindow)
{
    CHECK(Crypto::Init());
    const Crypto::Key key = Crypto::RandomKey(), other = Crypto::RandomKey();
    const std::vector<uint8_t> aad = { 1, 2, 3 }, plain = Bytes(300, 9);
    std::vector<uint8_t> sealed(plain.size() + Crypto::TagSize), opened(plain.size());
    Crypto::Seal(key, 1, 42, aad, plain.data(), plain.size(), sealed.data());
    CHECK(!std::equal(plain.begin(), plain.end(), sealed.begin()));
    CHECK(Crypto::Open(key, 1, 42, aad, sealed.data(), sealed.size(), opened.data()) && opened == plain);
    // Another key, nonce (counter or direction) or aad, a changed byte anywhere, a cut tag: refused.
    CHECK(!Crypto::Open(other, 1, 42, aad, sealed.data(), sealed.size(), opened.data()));
    CHECK(!Crypto::Open(key, 1, 43, aad, sealed.data(), sealed.size(), opened.data()));
    CHECK(!Crypto::Open(key, 2, 42, aad, sealed.data(), sealed.size(), opened.data()));
    CHECK(!Crypto::Open(key, 1, 42, std::vector<uint8_t>{ 1, 2, 4 }, sealed.data(), sealed.size(), opened.data()));
    for (size_t i = 0; i < sealed.size(); i += 37)
    {
        auto bad = sealed;
        bad[i] ^= 0x20;
        CHECK(!Crypto::Open(key, 1, 42, aad, bad.data(), bad.size(), opened.data()));
    }
    CHECK(!Crypto::Open(key, 1, 42, aad, sealed.data(), Crypto::TagSize - 1, opened.data()));
    // X25519: both sides agree; a low-order public key (all zero) is refused.
    const auto a = Crypto::KeyPair::Generate(), b = Crypto::KeyPair::Generate();
    Crypto::Key ab, ba, zero{};
    CHECK(Crypto::Agree(a.Secret, b.Public, ab) && Crypto::Agree(b.Secret, a.Public, ba) && Crypto::Equal(ab, ba));
    CHECK(!Crypto::Agree(a.Secret, zero, ab));
    CHECK(Crypto::Equal(Crypto::KeyPair::FromSecret(a.Secret).Public, a.Public));
    // Keys as text; derivation separates purposes.
    Crypto::Key parsed;
    CHECK(Crypto::FromHex("  " + Crypto::ToHex(a.Public) + "\n", parsed) && Crypto::Equal(parsed, a.Public));
    CHECK(!Crypto::FromHex(Crypto::ToHex(a.Public).substr(1), parsed) && !Crypto::FromHex(std::string(64, 'g'), parsed));
    CHECK(!Crypto::Equal(Crypto::Derive(key, "to server"), Crypto::Derive(key, "to client")));
    CHECK(Crypto::Fingerprint(a.Public).size() == 17);
    // The replay window: new counters pass, a repeat does not, reordering within the window is fine, older is not.
    ReplayWindow window;
    CHECK(window.Fresh(1));
    window.Accept(1);
    CHECK(!window.Fresh(1) && window.Fresh(3) && window.Fresh(2));
    window.Accept(3);
    window.Accept(2);
    CHECK(!window.Fresh(2) && !window.Fresh(3) && window.Fresh(4));
    window.Accept(1000);
    CHECK(window.Fresh(500) && window.Fresh(999) && !window.Fresh(1000));
    window.Accept(1030);
    CHECK(!window.Fresh(3) && window.Fresh(1029) && window.Fresh(10)); // 10 is 1020 behind: still inside
    window.Accept(5000);
    CHECK(!window.Fresh(1030) && !window.Fresh(3976) && window.Fresh(3977) && window.Highest() == 5000);
    // A server identity file: made once (owner only), read back the same.
    const auto dir = std::filesystem::temp_directory_path() / ("zamin-net-key-" + std::to_string(uint64_t(UUID())));
    Crypto::Key first, second;
    bool created = false;
    CHECK(Crypto::LoadOrCreateSecretKey(dir / "id.key", first, &created) && created);
    CHECK(Crypto::LoadOrCreateSecretKey(dir / "id.key", second, &created) && !created && Crypto::Equal(first, second));
    CHECK((std::filesystem::status(dir / "id.key").permissions() & std::filesystem::perms::group_read) == std::filesystem::perms::none);
    FileSystem::WriteTextFile(dir / "bad.key", "not a key\n");
    std::string error;
    CHECK(!Crypto::LoadSecretKey(dir / "bad.key", first, &error) && error.find("64 hex") != std::string::npos);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST(NetPacketsAreEncryptedAndTamperedReplayedOrForgedOnesRefused)
{
    TappedLink link;
    link.Step(10);
    CHECK(link.client.IsConnected() && link.server.GetClientCount() == 1);
    const uint32_t id = link.client.GetClientId();
    const Address serverAddress = Address::Loopback(7000), clientAddress = link.clientTap->GetLocalAddress();
    // What a message says never shows on the wire, nor does the resume secret (it is derived, not sent).
    const std::string marker = "PLAIN-TEXT-MARKER-0123456789";
    std::vector<uint8_t> text(marker.begin(), marker.end());
    CHECK(link.client.Send(text, true) && link.server.Send(id, text, false));
    link.Step(5);
    CHECK(link.Messages(link.serverEvents) == 1 && link.Messages(link.clientEvents) == 1);
    const Crypto::Key secret = link.client.GetResumeSecret();
    for (const auto* list : { &link.clientTap->Sent, &link.serverTap->Sent })
        for (const auto& p : *list)
        {
            CHECK(!Contains(p, text.data(), text.size()));
            CHECK(!Contains(p, secret.data(), 8));
        }
    // Every data packet of the session is a sealed one: counter + tag on top of what Connection wrote.
    for (const auto& p : link.clientTap->OfType(PacketType::Data)) CHECK(p.size() >= 11 + Crypto::TagSize);
    // An unreliable message in a packet of its own, captured.
    link.client.Send(Bytes(24, 77), false);
    const size_t before = link.clientTap->Sent.size();
    link.client.Flush(link.clock.T);
    CHECK(link.clientTap->Sent.size() == before + 1);
    const std::vector<uint8_t> captured = link.clientTap->Sent.back();
    link.serverEvents.clear();
    link.Step(2);
    CHECK(link.Messages(link.serverEvents) == 1);
    // Replayed (the same bytes again, from the client's address): dropped by the window, nothing delivered twice.
    link.serverEvents.clear();
    const uint64_t replayed = link.server.GetCounters().Replayed;
    for (int i = 0; i < 3; ++i) link.clientTap->Inject(serverAddress, captured);
    link.Step(2);
    CHECK(link.Messages(link.serverEvents) == 0 && link.server.GetCounters().Replayed == replayed + 3);
    // Tampered: a packet held back on the way, every byte after the type changed in turn (counter, ciphertext,
    // tag) - the tag never checks out; the counter is only taken once a packet authenticates, so the untouched
    // original still arrives after its tampered copies.
    link.clientTap->Hold = true;
    link.client.Send(Bytes(24, 78), false);
    link.client.Flush(link.clock.T);
    link.clientTap->Hold = false;
    CHECK(link.clientTap->Held.size() == 1);
    const std::vector<uint8_t> fresh = link.clientTap->Held.front().second;
    link.clientTap->Held.clear();
    const uint64_t failed = link.server.GetCounters().AuthFailed + link.server.GetCounters().Replayed;
    size_t tampered = 0;
    for (size_t i = 3; i < fresh.size(); ++i)
    {
        auto bad = fresh;
        bad[i] ^= 0x01;
        link.clientTap->Inject(serverAddress, bad);
        ++tampered;
    }
    link.Step(2);
    // (a changed counter may name one seen already: dropped as a replay before the tag is even checked)
    CHECK(link.Messages(link.serverEvents) == 0 && link.server.GetCounters().AuthFailed + link.server.GetCounters().Replayed == failed + tampered);
    CHECK(link.server.GetCounters().AuthFailed > tampered / 2);
    link.clientTap->Inject(serverAddress, fresh);
    link.Step(2);
    CHECK(link.Messages(link.serverEvents) == 1 && link.serverEvents.back().Payload.Data == Bytes(24, 78));
    link.serverEvents.clear();
    // Truncated / extended / a forged goodbye: refused too, and none of it costs the client its connection (a
    // spoofed source must not get a client kicked for malformed packets).
    auto cut = captured;
    cut.resize(cut.size() - 1);
    auto longer = captured;
    longer.push_back(0);
    longer[3] ^= 0x40;
    link.clientTap->Inject(serverAddress, cut);
    link.clientTap->Inject(serverAddress, longer);
    Writer bye;
    bye.U16(PacketMagic);
    bye.U8(uint8_t(PacketType::Disconnect));
    bye.U64(1u << 30);
    bye.Data().resize(bye.Size() + 1 + Crypto::TagSize, 0x55);
    for (int i = 0; i < 200; ++i) link.clientTap->Inject(serverAddress, bye.Data());
    link.Step(3);
    CHECK(link.server.HasClient(id) && link.client.IsConnected() && link.server.GetClients().front().AuthFailed >= tampered);
    // The same toward the client: a replayed / forged packet from the server's address is dropped there.
    const auto fromServer = link.serverTap->OfType(PacketType::Data).back();
    link.serverTap->Inject(clientAddress, fromServer);
    auto forged = fromServer;
    forged.back() ^= 0xFF;
    forged[3] ^= 0x80;
    link.serverTap->Inject(clientAddress, forged);
    link.Step(2);
    CHECK(link.client.GetCounters().Replayed >= 1 && link.client.GetCounters().AuthFailed >= 1 && link.client.IsConnected());
    // Reordered: three packets held and delivered last-first - all three arrive (inside the window).
    link.serverEvents.clear();
    link.clientTap->Hold = true;
    for (uint32_t i = 0; i < 3; ++i)
    {
        link.client.Send(Bytes(16, 500 + i), false);
        link.client.Flush(link.clock.T);
    }
    link.clientTap->Hold = false;
    for (auto it = link.clientTap->Held.rbegin(); it != link.clientTap->Held.rend(); ++it) link.clientTap->Inject(it->first, it->second);
    link.clientTap->Held.clear();
    link.Step(2);
    std::set<uint32_t> got;
    for (const auto& e : link.serverEvents)
        if (e.Type == TransportEvent::Kind::Message) got.insert(IdOf(e.Payload.Data));
    CHECK(got.contains(500) && got.contains(501) && got.contains(502));
    // A packet from long ago (more than the window behind) is refused even though Connection's 16-bit sequence
    // could have wrapped around to it.
    for (int i = 0; i < int(ReplayWindow::Size) + 10; ++i)
    {
        link.client.Send(Bytes(8, uint32_t(i)), false);
        link.client.Flush(link.clock.T);
        if (i % 50 == 0) link.Step();
    }
    link.Step(2);
    link.serverEvents.clear();
    link.clientTap->Inject(serverAddress, captured);
    link.Step(2);
    CHECK(link.Messages(link.serverEvents) == 0 && link.server.HasClient(id));
    // A real goodbye still works (sealed, it checks out).
    link.client.Disconnect();
    link.Step(2);
    CHECK(link.server.GetClientCount() == 0);
}

TEST(NetSealedPacketsSurviveRandomAndMutatedInput)
{
    // The encrypted decode path fuzzed: 20000 mutated copies of real sealed packets (data and goodbyes, both ways)
    // and random ones with the right header, from the peers' own addresses. Nothing is delivered, nothing crashes
    // or reads out of bounds (ASan in the sanitizer job), and the session still works afterwards.
    TappedLink link;
    link.Step(10);
    const uint32_t id = link.client.GetClientId();
    for (uint32_t i = 0; i < 20; ++i)
    {
        link.client.Send(Bytes(10 + i * 40, i), i % 2);
        link.server.Send(id, Bytes(10 + i * 40, 100 + i), i % 2);
        link.Step();
    }
    link.Step(30); // everything delivered and acked: what arrives from here on is the fuzz
    const auto toServer = link.clientTap->OfType(PacketType::Data), toClient = link.serverTap->OfType(PacketType::Data);
    CHECK(toServer.size() > 10 && toClient.size() > 10);
    const Address serverAddress = Address::Loopback(7000), clientAddress = link.clientTap->GetLocalAddress();
    std::mt19937 random(4321);
    link.serverEvents.clear();
    link.clientEvents.clear();
    for (int i = 0; i < 20000; ++i)
    {
        const bool up = i % 2 == 0;
        const auto& pool = up ? toServer : toClient;
        std::vector<uint8_t> data = pool[random() % pool.size()];
        switch (random() % 5)
        {
            case 0: data[3 + random() % 8] = uint8_t(random()); break;                 // another counter
            case 1: data[random() % data.size()] ^= uint8_t(1 + random() % 255); break; // a flipped byte
            case 2: data.resize(random() % data.size()); break;                         // cut
            case 3: data.resize(data.size() + 1 + random() % 64, uint8_t(random())); break;
            default:
                data.resize(random() % 1300);
                for (auto& b : data) b = uint8_t(random());
                if (data.size() > 3)
                {
                    data[0] = 0x5A;
                    data[1] = 0x4D;
                    data[2] = uint8_t(random() % 2 ? PacketType::Data : PacketType::Disconnect);
                }
        }
        (up ? link.clientTap : link.serverTap)->Inject(up ? serverAddress : clientAddress, data);
        if (i % 200 == 0) link.Step();
    }
    link.Step(2);
    CHECK(link.Messages(link.serverEvents) == 0 && link.Messages(link.clientEvents) == 0);
    CHECK(link.server.GetCounters().AuthFailed + link.server.GetCounters().Replayed > 5000);
    CHECK(link.client.GetCounters().AuthFailed + link.client.GetCounters().Replayed > 5000);
    CHECK(link.server.HasClient(id) && link.client.IsConnected());
    CHECK(link.client.Send(Bytes(64, 1), true) && link.server.Send(id, Bytes(64, 2), true));
    link.Step(5);
    CHECK(link.Messages(link.serverEvents) == 1 && link.Messages(link.clientEvents) == 1);
}

TEST(NetHandshakePinsTheServerKeyChecksThePasswordAndRefusesOldClients)
{
    auto serverSettings = Settings();
    const auto identity = Crypto::KeyPair::Generate();
    serverSettings.ServerSecretKey = identity.Secret;
    serverSettings.Password = "open sesame";
    auto good = Settings();
    good.PinnedServerKey = identity.Public;
    good.Password = "open sesame";
    {
        // The right key and password: connected, the key is the server's.
        TappedLink link(serverSettings, good);
        link.Step(10);
        CHECK(link.client.IsConnected() && link.client.IsServerKeyPinned() && Crypto::Equal(link.client.GetServerKey(), identity.Public));
        CHECK(Crypto::Equal(link.server.GetPublicKey(), identity.Public) && link.server.RequiresPassword());
        // The password never travels, not even sealed (only an HMAC proof does).
        for (const auto& p : link.clientTap->Sent) CHECK(!Contains(p, reinterpret_cast<const uint8_t*>("open sesame"), 11));
    }
    {
        // Another pinned key (a man in the middle, or the wrong server): refused before anything is sent sealed.
        auto pinned = good;
        pinned.PinnedServerKey = Crypto::KeyPair::Generate().Public;
        TappedLink link(serverSettings, pinned);
        link.Step(10);
        CHECK(!link.client.IsConnected() && link.client.GetLastReason() == DisconnectReason::ServerKeyMismatch);
        CHECK(link.clientTap->OfType(PacketType::ChallengeResponse).empty() && link.server.GetClientCount() == 0);
        CHECK(std::string(DisconnectReasonName(DisconnectReason::ServerKeyMismatch)).find("pinned") != std::string::npos);
    }
    for (const char* password : { "open sesame!", "" })
    {
        // The wrong password, or none: denied with the reason.
        auto wrong = good;
        wrong.Password = password;
        TappedLink link(serverSettings, wrong);
        link.Step(10);
        CHECK(!link.client.IsConnected() && link.client.GetLastReason() == DisconnectReason::WrongPassword);
        CHECK(link.server.GetClientCount() == 0 && link.server.GetCounters().Denied[size_t(DisconnectReason::WrongPassword)] >= 1);
    }
    {
        // A man in the middle who swaps the server key in the challenge but cannot make the server's answers: the
        // client's sealed response does not open at the server (no session), the client gives up.
        auto tofu = good;
        tofu.PinnedServerKey = {};
        TappedLink link(serverSettings, tofu);
        const Crypto::Key fake = Crypto::KeyPair::Generate().Public;
        link.serverTap->Rewrite = [&](std::vector<uint8_t>& p) {
            if (p.size() == 3 + 8 + 32 + 32 && p[2] == uint8_t(PacketType::Challenge)) std::copy(fake.begin(), fake.end(), p.end() - 32);
        };
        link.Step(90);
        CHECK(!link.client.IsConnected() && link.client.GetLastReason() == DisconnectReason::HandshakeFailed);
        CHECK(link.server.GetClientCount() == 0 && link.server.GetCounters().AuthFailed >= 1);
    }
    {
        // Trust on first use: an unpinned client takes the first key and holds a reconnect to it - a server that
        // comes back with another identity (a man in the middle on the second attempt) is refused.
        auto tofu = good;
        tofu.PinnedServerKey = {};
        TappedLink link(serverSettings, tofu);
        link.Step(10);
        CHECK(link.client.IsConnected() && !link.client.IsServerKeyPinned() && Crypto::Equal(link.client.GetServerKey(), identity.Public));
        link.server.Stop();
        link.Step(2);
        CHECK(!link.client.IsConnected() && link.client.GetLastReason() == DisconnectReason::Shutdown);
        auto impostor = serverSettings;
        impostor.ServerSecretKey = Crypto::KeyPair::Generate().Secret;
        link.server.Start(link.net->Open(7000), impostor);
        CHECK(link.client.Reconnect());
        link.Step(10);
        CHECK(!link.client.IsConnected() && link.client.GetLastReason() == DisconnectReason::ServerKeyMismatch);
    }
    {
        // An old client (transport version 1: the clear-text layer) is told why, in the reply layout it reads.
        TappedLink link(serverSettings, good);
        auto old = link.net->Open(7300);
        Writer w;
        w.U16(PacketMagic);
        w.U8(uint8_t(PacketType::ConnectRequest));
        w.U16(1);
        w.U16(Settings().ProtocolVersion);
        w.U64(Settings().ProjectId);
        w.U64(0xABCDEF);
        w.Data().resize(256, 0);
        old->Send(Address::Loopback(7000), w.Data().data(), w.Size());
        link.Step();
        Address from;
        std::vector<uint8_t> reply;
        CHECK(old->Receive(from, reply) && reply.size() == 12);
        Reader r(reply);
        CHECK(r.U16() == PacketMagic && r.U8() == uint8_t(PacketType::Deny) && r.U64() == 0xABCDEF && r.U8() == uint8_t(DisconnectReason::WrongVersion));
    }
}

// ------------------------------------------------------------------ the session
namespace {
    class NetProbe : public ScriptableEntity
    {
    public:
        int Score = 0;
        std::string Label = "none";
        int Secret = 0;
        int Notified = 0, Pings = 0, Flashes = 0, Notices = 0;
        uint32_t LastSender = 0;
        glm::vec3 LastFlash{ 0 };
        void OnScore() { ++Notified; }
        void AddScore(int amount)
        {
            Score += amount;
            LastSender = RpcSender();
        }
        void Ping() { ++Pings; LastSender = RpcSender(); }
        void Flash(glm::vec3 at)
        {
            ++Flashes;
            LastFlash = at;
        }
        void Notice(const std::string& text)
        {
            ++Notices;
            Label = text;
        }
    };
    std::unique_ptr<ScriptRegistrar> RegisterNetProbe()
    {
        return std::make_unique<ScriptRegistrar>("NetProbe", []() -> ScriptableEntity* { return new NetProbe; },
            std::vector<ScriptMember>{ ZM_REPLICATED_NOTIFY(NetProbe, Score, OnScore), ZM_REPLICATED(NetProbe, Label), ZM_FIELD(NetProbe, Secret),
                                       ZM_SERVER_RPC(NetProbe, AddScore, "Amount"), ZM_SERVER_RPC(NetProbe, Ping).AnyClient(),
                                       ZM_MULTICAST_RPC(NetProbe, Flash, "At"), ZM_CLIENT_RPC(NetProbe, Notice, "Text") });
    }
    NetProbe* Probe(Entity e)
    {
        auto* nsc = e ? e.TryGetComponent<NativeScriptComponent>() : nullptr;
        return nsc ? dynamic_cast<NetProbe*>(nsc->Instance) : nullptr;
    }

    // A temporary project with the player prefab (predicted movement, the probe script), a pickup prefab and the
    // graphs of the graph tests; one server scene and client scenes with the same scene objects.
    struct World
    {
        Clock clock;
        std::filesystem::path Root = std::filesystem::temp_directory_path() / ("zamin-net-" + std::to_string(uint64_t(UUID())));
        Ref<Project> Previous = Project::GetActive();
        std::unique_ptr<ScriptRegistrar> Registrar = RegisterNetProbe();
        std::shared_ptr<LoopbackNetwork> Net = LoopbackNetwork::Create();
        std::unique_ptr<Scene> ServerScene;
        std::vector<std::unique_ptr<Scene>> ClientScenes;
        Session Server;
        std::vector<std::unique_ptr<Session>> Clients;
        std::map<Session*, glm::vec2> Inputs;
        SessionSettings Settings;
        static constexpr uint64_t Board = 4242, Far = 4343;

        World()
        {
            std::filesystem::create_directories(Root / "Assets/Prefabs");
            std::filesystem::create_directories(Root / "Assets/Scripts");
            Project::New();
            CHECK(Project::SaveActive(Root / "Net.zproject"));
            Scene author;
            auto player = author.CreateEntity("Player");
            player.AddComponent<NetworkIdentityComponent>();
            auto& nt = player.AddComponent<NetworkTransformComponent>();
            nt.Mode = NetworkTransformComponent::SyncMode::Predict;
            nt.MoveSpeed = 4.0f;
            nt.ClampToBounds = true;
            nt.BoundsMin = { -20, -20 };
            nt.BoundsMax = { 20, 20 };
            player.AddComponent<NativeScriptComponent>().ClassName = "NetProbe";
            CHECK(author.SavePrefab(player, Root / "Assets/Prefabs/Player.zprefab"));
            auto pickup = author.CreateEntity("Pickup");
            pickup.AddComponent<NetworkIdentityComponent>();
            pickup.AddComponent<NetworkTransformComponent>();
            CHECK(author.SavePrefab(pickup, Root / "Assets/Prefabs/Pickup.zprefab"));
            Settings.Transport = ::Settings();
            Settings.TickRate = 30;
            Settings.RelevanceRadius = 15.0f;
            ServerScene = Make();
            CHECK(Server.StartServer(*ServerScene, Net->Open(7300), Settings));
        }
        ~World()
        {
            Clients.clear();
            Server.Stop();
            for (auto& s : ClientScenes) s->OnRuntimeStop();
            ServerScene->OnRuntimeStop();
            Project::SetActive(Previous);
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
        // The scene both sides load: a scoreboard (a scene object with the probe) and a far-away marker.
        std::unique_ptr<Scene> Make()
        {
            auto scene = std::make_unique<Scene>();
            auto board = scene->CreateEntityWithUUID(UUID(Board), "Board");
            board.AddComponent<NetworkIdentityComponent>();
            board.AddComponent<NativeScriptComponent>().ClassName = "NetProbe";
            auto far = scene->CreateEntityWithUUID(UUID(Far), "Far");
            far.AddComponent<NetworkIdentityComponent>();
            far.GetComponent<TransformComponent>().Translation = { 500, 0, 0 };
            scene->OnRuntimeStart();
            return scene;
        }
        Session& AddClient(const ConditionerSettings& c = {}, uint32_t resumeId = 0, const Crypto::Key& token = {})
        {
            ClientScenes.push_back(Make());
            Clients.push_back(std::make_unique<Session>());
            std::unique_ptr<Socket> socket = Net->Open();
            if (c.Enabled) socket = std::make_unique<LinkConditioner>(std::move(socket), c);
            Session* s = Clients.back().get();
            s->SetInputSource([this, s](Entity) { return Inputs[s]; });
            CHECK(s->StartClient(*ClientScenes.back(), std::move(socket), Address::Loopback(7300), Settings, resumeId, token));
            return *s;
        }
        void Step(int frames = 1, float dt = 1.0f / 60.0f)
        {
            for (int f = 0; f < frames; ++f)
            {
                clock.T += dt;
                for (auto& s : ClientScenes) s->UpdateRuntime(dt);
                ServerScene->UpdateRuntime(dt);
            }
        }
        Entity Player(uint32_t client) { return Server.Spawn("Prefabs/Player.zprefab", { float(client) * 2.0f, 0, 0 }, client); }
    };
    glm::vec3 At(Entity e) { return e ? e.GetComponent<TransformComponent>().Translation : glm::vec3(-9999); }
}

TEST(NetSessionReplicatesSpawnsFieldsAndTransformsWithDeltaCompression)
{
    World w;
    auto& a = w.AddClient();
    auto& b = w.AddClient();
    w.Step(20);
    CHECK(a.IsConnected() && b.IsConnected() && a.GetLocalClient() != b.GetLocalClient());
    Entity pa = w.Player(a.GetLocalClient()), pb = w.Player(b.GetLocalClient());
    CHECK(pa && pb && Probe(pa));
    w.Step(30);
    // Both clients have both players (the prefab spawned there) at the server's positions, with the owners.
    for (auto* s : { &a, &b })
    {
        CHECK(s->FindEntity(pa.GetComponent<NetworkIdentityComponent>().NetId) && s->FindEntity(pb.GetComponent<NetworkIdentityComponent>().NetId));
        Entity mine = s->OwnedEntity(s->GetLocalClient());
        CHECK(mine && s->IsOwner(mine) && glm::length(At(mine) - At(s == &a ? pa : pb)) < 1e-4f);
    }
    // Replicated fields follow the server's (with the notify), the plain field does not.
    Probe(pa)->Score = 7;
    Probe(pa)->Label = "seven";
    Probe(pa)->Secret = 99;
    Entity board = w.ServerScene->GetEntityByUUID(UUID(World::Board));
    Probe(board)->Score = 3;
    w.Step(10);
    Entity remote = b.FindEntity(pa.GetComponent<NetworkIdentityComponent>().NetId);
    CHECK(Probe(remote) && Probe(remote)->Score == 7 && Probe(remote)->Label == "seven" && Probe(remote)->Secret == 0 && Probe(remote)->Notified >= 1);
    CHECK(Probe(w.ClientScenes[0]->GetEntityByUUID(UUID(World::Board)))->Score == 3);
    // Delta compression: with nothing changing, a snapshot is a few bytes (no entity in it).
    w.Step(60);
    const auto before = w.Server.GetStats();
    w.Step(60);
    const auto idle = w.Server.GetStats();
    const double bytesPerSnapshot = double(idle.SnapshotBytes - before.SnapshotBytes) / double(idle.SnapshotsSent - before.SnapshotsSent);
    CHECK(idle.SnapshotsSent - before.SnapshotsSent == 60 && bytesPerSnapshot < 12);
    CHECK(idle.ReplicatedEntities == 0);
    // One moving entity: only its position goes (about 12 bytes of state plus the headers).
    for (int i = 0; i < 60; ++i)
    {
        board.GetComponent<TransformComponent>().Translation.y += 0.05f;
        w.Step();
    }
    const auto moving = w.Server.GetStats();
    const double movingBytes = double(moving.SnapshotBytes - idle.SnapshotBytes) / double(moving.SnapshotsSent - idle.SnapshotsSent);
    CHECK(movingBytes > 12 && movingBytes < 30);
    // Clients show it interpolated (about InterpolationDelay behind), and settle on the server's position.
    w.Step(30);
    CHECK(std::abs(At(w.ClientScenes[1]->GetEntityByUUID(UUID(World::Board))).y - At(board).y) < 1e-4f);
    // Despawn reaches every client.
    const uint32_t gone = pb.GetComponent<NetworkIdentityComponent>().NetId;
    CHECK(w.Server.Despawn(pb));
    w.Step(20);
    CHECK(!a.FindEntity(gone) && !b.FindEntity(gone));
}

// A long session's bookkeeping (docs/Quality.md, the soak): a client's record of entities the server destroyed must not
// outlive them. Under loss the same removal comes again in later deltas (until the server sees the ack); each repeat used
// to add the id back after its entity was gone, so a client collecting coins for an hour kept every coin's id.
TEST(NetDestroyedEntityRecordsStayBoundedOverALongSession)
{
    World w;
    ConditionerSettings c;
    c.Enabled = true;
    c.LatencyMs = 30;
    c.LossPercent = 20;
    c.Seed = 9;
    auto& a = w.AddClient(c);
    w.Step(60);
    CHECK(a.IsConnected());
    for (int round = 0; round < 120; ++round)
    {
        Entity pickup = w.Server.Spawn("Prefabs/Pickup.zprefab", { float(round % 5), 0, 0 });
        w.Step(6);
        CHECK(w.Server.Despawn(pickup));
        w.Step(6);
    }
    w.Step(120);
    const SessionStats st = a.GetStats();
    if (st.RemovalRecords > 2)
        std::printf("    removal records kept: %zu of 120 removed entities\n", st.RemovalRecords);
    CHECK(st.RemovalRecords <= 2);
    CHECK(st.NetworkedEntities <= 4);
}

TEST(NetInterestManagementSpawnsAndDespawnsByDistance)
{
    World w;
    auto& a = w.AddClient();
    w.Step(20);
    Entity player = w.Player(a.GetLocalClient());
    Entity pickup = w.Server.Spawn("Prefabs/Pickup.zprefab", { 30, 0, 0 });
    CHECK(player && pickup);
    w.Step(20);
    const uint32_t id = pickup.GetComponent<NetworkIdentityComponent>().NetId;
    // Out of the 15 m radius: not on the client; a scene object out of interest is hidden (Far at 500 m), one that
    // is always relevant is not.
    const uint32_t far = w.ServerScene->GetEntityByUUID(UUID(World::Far)).GetComponent<NetworkIdentityComponent>().NetId;
    CHECK(!a.FindEntity(id) && !a.FindEntity(far) && !w.ClientScenes[0]->GetEntityByUUID(UUID(World::Far)).IsActive());
    w.ServerScene->GetEntityByUUID(UUID(World::Far)).GetComponent<NetworkIdentityComponent>().AlwaysRelevant = true;
    w.Step(10);
    CHECK(a.FindEntity(far) && w.ClientScenes[0]->GetEntityByUUID(UUID(World::Far)).IsActive() && At(a.FindEntity(far)).x == 500);
    pickup.GetComponent<TransformComponent>().Translation.x = 10;
    w.Step(10);
    CHECK(a.FindEntity(id) && std::abs(At(a.FindEntity(id)).x - 10) < 1e-4f);
    // Just past the radius it stays (hysteresis), well past it it despawns.
    pickup.GetComponent<TransformComponent>().Translation.x = 15.8f;
    w.Step(10);
    CHECK(a.FindEntity(id));
    pickup.GetComponent<TransformComponent>().Translation.x = 25;
    w.Step(10);
    CHECK(!a.FindEntity(id));
    CHECK(w.Server.GetClients().size() == 1 && w.Server.GetClients()[0].Relevant == 3);
}

TEST(NetPredictionAndReconciliationConvergeUnderLatencyAndLoss)
{
    World w;
    ConditionerSettings c;
    c.Enabled = true;
    c.LatencyMs = 80;
    c.JitterMs = 20;
    c.LossPercent = 10;
    c.Seed = 3;
    auto& a = w.AddClient(c);
    auto& b = w.AddClient();
    w.Step(60);
    CHECK(a.IsConnected());
    Entity server = w.Player(a.GetLocalClient());
    w.Step(60);
    Entity mine = a.OwnedEntity(a.GetLocalClient());
    CHECK(mine);
    // The client moves at once: after one frame of input it is ahead of the server (which has not seen it yet).
    w.Inputs[&a] = { 1, 0 };
    const float start = At(mine).x;
    w.Step(4);
    CHECK(At(mine).x > start + 0.1f && At(server).x < At(mine).x);
    // A zig-zag for 3 seconds: the client never waits for the server, and both end where the inputs say.
    for (int i = 0; i < 180; ++i)
    {
        w.Inputs[&a] = { (i / 30) % 2 ? -1.0f : 1.0f, i % 45 < 20 ? 0.5f : -0.5f };
        w.Step();
    }
    w.Inputs[&a] = { 0, 0 };
    w.Step(90);
    const float error = glm::length(At(mine) - At(server));
    CHECK(error < 1e-3f);
    // The other client sees the same place (interpolated), the clamp holds on both sides.
    Entity seen = b.FindEntity(server.GetComponent<NetworkIdentityComponent>().NetId);
    CHECK(glm::length(At(seen) - At(server)) < 1e-3f);
    w.Inputs[&a] = { 1, 0 };
    w.Step(400);
    w.Inputs[&a] = { 0, 0 };
    w.Step(60);
    CHECK(std::abs(At(server).x - 20) < 1e-4f && std::abs(At(mine).x - 20) < 1e-3f);
    // Lost inputs were caught up by the redundancy; the server never moved faster than one input a tick.
    CHECK(w.Server.GetStats().InputsReceived > 300);
    // A cheating input (a diagonal of length 1.41) is refused, not applied.
    Writer cheat;
    cheat.U8(10);
    cheat.VarU(0); // the scene generation
    cheat.VarU(0); // the client's view time
    cheat.VarU(0);
    cheat.VarU(1);
    cheat.VarU(1000000);
    cheat.U16(32767); // (1, 1): longer than 1
    cheat.U16(32767);
    const uint64_t rejected = w.Server.GetStats().InputsRejected;
    // (sent on b's own connection: its transport is reachable through a raw ClientTransport of its own)
    ClientTransport raw;
    raw.Connect(w.Net->Open(), Address::Loopback(7300), [&] { auto t = w.Settings.Transport; t.ProtocolVersion = uint16_t(t.ProtocolVersion * 31u + SessionProtocol); return t; }());
    for (int i = 0; i < 20; ++i)
    {
        w.clock.T += 1.0 / 60.0;
        raw.Update(w.clock.T);
        if (raw.IsConnected()) raw.Send(cheat.Data(), false);
        raw.Flush(w.clock.T);
        w.ServerScene->UpdateRuntime(1.0f / 60.0f);
    }
    CHECK(w.Server.GetStats().InputsRejected > rejected);
}

TEST(NetRpcsRunWhereTheyShouldAndInvalidCallsAreRejected)
{
    World w;
    auto& a = w.AddClient();
    auto& b = w.AddClient();
    w.Step(20);
    Entity pa = w.Player(a.GetLocalClient()), pb = w.Player(b.GetLocalClient());
    w.Step(30);
    Entity mineA = a.OwnedEntity(a.GetLocalClient());
    Entity theirsOnA = a.FindEntity(pb.GetComponent<NetworkIdentityComponent>().NetId);
    // A server RPC from the owner runs on the server with its sender.
    CHECK(a.Call(mineA, "AddScore", { 5 }, false));
    w.Step(10);
    CHECK(Probe(pa)->Score == 5 && Probe(pa)->LastSender == a.GetLocalClient());
    // ... and the replicated result comes back to both clients.
    CHECK(Probe(mineA)->Score == 5 && Probe(b.FindEntity(pa.GetComponent<NetworkIdentityComponent>().NetId))->Score == 5);
    // Not the owner: refused on the client already; a forged message is refused on the server.
    std::string why;
    CHECK(!a.Call(theirsOnA, "AddScore", { 5 }, false, &why) && why.find("own") != std::string::npos);
    // Wrong argument types / count, unknown and non-RPC methods: refused before sending.
    CHECK(!a.Call(mineA, "AddScore", { "five" }, false, &why) && why.find("Amount") != std::string::npos);
    CHECK(!a.Call(mineA, "AddScore", { 1.5 }, false, &why));
    CHECK(!a.Call(mineA, "AddScore", nlohmann::json::array(), false, &why));
    CHECK(!a.Call(mineA, "Missing", nlohmann::json::array(), false, &why));
    CHECK(!a.Call(mineA, "Flash", { { 1, 2, 3 } }, false, &why) && why.find("server") != std::string::npos);
    // A client that skips its own checks: raw messages with wrong types / someone else's entity are rejected.
    auto forge = [&](uint32_t netId, const char* name, const nlohmann::json& args) {
        Writer m;
        m.U8(11);
        m.VarU(netId);
        m.U8(0);
        m.String(name);
        m.VarU(0); // the client's view time (lag compensation: none)
        EncodeValue(m, args);
        return m.Data();
    };
    ClientTransport raw;
    auto t = w.Settings.Transport;
    t.ProtocolVersion = uint16_t(t.ProtocolVersion * 31u + SessionProtocol);
    raw.Connect(w.Net->Open(), Address::Loopback(7300), t);
    const uint64_t rejected = w.Server.GetStats().RpcsRejected;
    for (int i = 0; i < 30; ++i)
    {
        w.clock.T += 1.0 / 60.0;
        raw.Update(w.clock.T);
        if (raw.IsConnected() && i == 20)
        {
            raw.Send(forge(pa.GetComponent<NetworkIdentityComponent>().NetId, "AddScore", { 100 }), true); // not its own
            raw.Send(forge(pa.GetComponent<NetworkIdentityComponent>().NetId, "Flash", { { 1, 2, 3 } }), true); // not a server RPC
            raw.Send(forge(999999, "AddScore", { 1 }), true);
        }
        raw.Flush(w.clock.T);
        w.ServerScene->UpdateRuntime(1.0f / 60.0f);
    }
    CHECK(Probe(pa)->Score == 5 && w.Server.GetStats().RpcsRejected == rejected + 3);
    // AnyClient: anyone may call it, on any entity.
    CHECK(b.Call(b.FindEntity(pa.GetComponent<NetworkIdentityComponent>().NetId), "Ping", nlohmann::json::array(), false));
    w.Step(10);
    CHECK(Probe(pa)->Pings == 1 && Probe(pa)->LastSender == b.GetLocalClient());
    // Multicast runs on the server and both clients; a client RPC on the owner's client only.
    CHECK(w.Server.Call(pa, "Flash", { { 1, 2, 3 } }, false));
    CHECK(w.Server.Call(pa, "Notice", { "hi" }, false));
    w.Step(10);
    CHECK(Probe(pa)->Flashes == 1 && Probe(mineA)->Flashes == 1 && Probe(b.FindEntity(pa.GetComponent<NetworkIdentityComponent>().NetId))->Flashes == 1);
    CHECK(Probe(mineA)->LastFlash == glm::vec3(1, 2, 3));
    CHECK(Probe(mineA)->Notices == 1 && Probe(b.FindEntity(pa.GetComponent<NetworkIdentityComponent>().NetId))->Notices == 0 && Probe(pa)->Notices == 0);
    // Rate limit: a burst far above MaxRpcsPerSecond is cut down.
    for (int i = 0; i < 200; ++i) a.Call(mineA, "AddScore", { 1 }, false);
    w.Step(20);
    CHECK(Probe(pa)->Score > 5 + 50 && Probe(pa)->Score < 5 + 80);
    // Without a session every RPC runs at once.
    Scene alone;
    auto e = alone.CreateEntity("Solo");
    e.AddComponent<NativeScriptComponent>().ClassName = "NetProbe";
    alone.OnRuntimeStart();
    CHECK(Net::Call(e, "AddScore", { 2 }, false) && Net::Call(e, "Flash", { { 0, 0, 1 } }, false) && Probe(e)->Score == 2 && Probe(e)->Flashes == 1);
    CHECK(Net::IsServer(alone) && !Net::IsClient(alone) && Net::IsOwner(e));
    alone.OnRuntimeStop();
}

TEST(NetClientReconnectsAndResumesItsPlayer)
{
    World w;
    auto& a = w.AddClient();
    w.Step(20);
    Entity player = w.Player(a.GetLocalClient());
    const UUID playerId = player.GetUUID();
    Probe(player)->Score = 11;
    w.Step(30);
    const uint32_t id = a.GetLocalClient();
    // The connection drops for 3 s (longer than the timeout): the client reconnects by itself.
    const uint16_t port = a.GetLocalAddress().Port;
    w.Net->SetBlocked(port, true);
    w.Step(180);
    CHECK(!a.IsConnected());
    w.Net->SetBlocked(port, false);
    w.Step(120);
    CHECK(a.IsConnected() && a.GetLocalClient() == id && player && Probe(player)->Score == 11);
    CHECK(a.OwnedEntity(id) && Probe(a.OwnedEntity(id))->Score == 11);
    // A new process resumes with the saved token: the same client id and player; leaving for good despawns it.
    // (killed: its goodbye never leaves - the port is blocked while it stops)
    const Crypto::Key token = a.GetResumeSecret();
    w.Net->SetBlocked(port, true);
    w.Clients.front()->Stop();
    w.Net->SetBlocked(port, false);
    auto& again = w.AddClient({}, id, token);
    w.Step(40);
    CHECK(again.IsConnected() && again.GetLocalClient() == id);
    w.Step(30);
    CHECK(again.OwnedEntity(id) && Probe(again.OwnedEntity(id))->Score == 11);
    again.Stop();
    w.Step(10);
    CHECK(!w.ServerScene->GetEntityByUUID(playerId));
}

// ------------------------------------------------------------------ graphs
namespace {
    Visual::Node N(uint32_t id, const char* kind, const char* name)
    {
        Visual::Node n;
        n.ID = id;
        n.Kind = kind;
        n.Inputs["Name"] = name;
        return n;
    }
    Visual::Graph NetGraph()
    {
        using namespace Visual;
        Graph g;
        g.Variables["Total"] = { Type::Number, 0.0 };
        g.Variables["Total"].Replicated = true;
        g.Variables["Reps"] = { Type::Number, 0.0 };
        g.Variables["Heard"] = { Type::String, std::string() };
        g.Variables["Joined"] = { Type::Number, 0.0 };
        RpcDefinition add;
        add.Kind = RpcDefinition::Target::Server;
        add.AnyClient = true;
        add.Params = { { "Amount", Type::Number, 0.0 } };
        g.Rpcs["Add"] = add;
        RpcDefinition shout;
        shout.Kind = RpcDefinition::Target::Multicast;
        shout.Params = { { "Text", Type::String, std::string() } };
        g.Rpcs["Shout"] = shout;
        auto node = [&](uint32_t id, const char* kind, Value inputs = Value::object()) {
            Node n;
            n.ID = id;
            n.Kind = kind;
            for (auto& [k, v] : inputs.items()) n.Inputs[k] = v;
            g.Nodes.push_back(n);
        };
        auto link = [&](uint32_t from, const char* output, uint32_t to, const char* input) { g.Links.push_back({ from, output, to, input }); };
        // Event.Rpc Add -> Total += Amount -> Multicast Shout("added")
        node(1, "Event.Rpc", { { "Name", "Add" } });
        node(2, "Get.Number", { { "Name", "Total" } });
        node(3, "Add");
        node(4, "Set.Number", { { "Name", "Total" } });
        node(5, "Net.CallMulticastRpc", { { "Name", "Shout" }, { "Text", "added" } });
        link(1, "Then", 4, "In");
        link(2, "Value", 3, "A");
        link(1, "Amount", 3, "B");
        link(3, "Value", 4, "Value");
        link(4, "Then", 5, "In");
        // Event.Rpc Shout -> Heard = Text
        node(6, "Event.Rpc", { { "Name", "Shout" } });
        node(7, "Set.String", { { "Name", "Heard" } });
        link(6, "Then", 7, "In");
        link(6, "Text", 7, "Value");
        // Event.Rep Total -> Reps += 1
        node(8, "Event.Rep", { { "Name", "Total" } });
        node(9, "Get.Number", { { "Name", "Reps" } });
        node(10, "Add", { { "B", 1.0 } });
        node(11, "Set.Number", { { "Name", "Reps" } });
        link(8, "Then", 11, "In");
        link(9, "Value", 10, "A");
        link(10, "Value", 11, "Value");
        // Event.ClientConnected -> Joined = Client; on a client a key press calls the server RPC.
        node(12, "Event.ClientConnected");
        node(13, "Set.Number", { { "Name", "Joined" } });
        link(12, "Then", 13, "In");
        link(12, "Client", 13, "Value");
        node(14, "Event.Custom", { { "Name", "Press" } });
        node(15, "Net.CallServerRpc", { { "Name", "Add" }, { "Amount", 4.0 } });
        link(14, "Then", 15, "In");
        return g;
    }
}

TEST(NetGraphRpcsReplicatedVariablesAndConnectionEvents)
{
    World w;
    CHECK(NetGraph().Save(w.Root / "Assets/Scripts/Net.zgraph"));
    auto diagnostics = Visual::Graph::Load(w.Root / "Assets/Scripts/Net.zgraph", w.Root / "Assets").Validate();
    CHECK(diagnostics.empty());
    // A graph on a scene object of a fresh server and two clients.
    w.Clients.clear();
    w.Server.Stop();
    auto attach = [](Scene& scene) {
        auto e = scene.CreateEntityWithUUID(UUID(5151), "Rules");
        e.AddComponent<NetworkIdentityComponent>();
        auto& nsc = e.AddComponent<NativeScriptComponent>();
        nsc.ClassName = "Zamin.VisualGraph";
        nsc.Fields["Graph"].Set(std::string("Scripts/Net.zgraph"));
        return e;
    };
    w.ServerScene->OnRuntimeStop();
    w.ServerScene = std::make_unique<Scene>();
    Entity rules = attach(*w.ServerScene);
    w.ServerScene->OnRuntimeStart();
    CHECK(w.Server.StartServer(*w.ServerScene, w.Net->Open(7300), w.Settings));
    std::vector<Entity> clientRules;
    for (int i = 0; i < 2; ++i)
    {
        w.ClientScenes.push_back(std::make_unique<Scene>());
        clientRules.push_back(attach(*w.ClientScenes.back()));
        w.ClientScenes.back()->OnRuntimeStart();
        w.Clients.push_back(std::make_unique<Session>());
        CHECK(w.Clients.back()->StartClient(*w.ClientScenes.back(), w.Net->Open(), Address::Loopback(7300), w.Settings));
    }
    w.Step(30);
    auto vm = [](Entity e) -> Visual::Machine& { return dynamic_cast<VisualGraphHost*>(e.GetComponent<NativeScriptComponent>().Instance)->VM; };
    CHECK(vm(rules).Error().empty() && vm(rules).Variables().at("Joined") == double(w.Clients[1]->GetLocalClient()));
    // A client's graph calls the server RPC (AnyClient): the server adds, multicasts; the replicated Total and
    // its Event.Rep reach both clients.
    vm(clientRules[0]).Event("Custom.Press");
    w.Step(20);
    CHECK(vm(rules).Variables().at("Total") == 4.0 && vm(rules).Variables().at("Heard") == "added");
    for (auto& e : clientRules)
    {
        CHECK(vm(e).Error().empty() && vm(e).Variables().at("Total") == 4.0 && vm(e).Variables().at("Heard") == "added");
        CHECK(vm(e).Variables().at("Reps") == 1.0);
    }
    // The node library has the networking nodes.
    for (const char* kind : { "Net.IsServer", "Net.IsClient", "Net.IsOwner", "Net.Spawn", "Net.Despawn", "Event.ClientDisconnected", "Net.CallClientRpc" })
        CHECK(Visual::Catalog().contains(kind) && Visual::Catalog().at(kind).Category == "Networking");
    // A server RPC call with a wrong argument type is refused by the session (the graph checks its pins too).
    std::string why;
    CHECK(!w.Clients[0]->Call(clientRules[0], "Add", { "x" }, true, &why) && why.find("Amount") != std::string::npos);
    CHECK(!w.Clients[0]->Call(clientRules[0], "Shout", { "x" }, true, &why));
}

TEST(NetGraphFormat7ValidationAndMigration)
{
    using namespace Visual;
    // Format 6 files (no RPCs) load unchanged and are written back as the current format (8).
    Graph old;
    old.Variables["Score"] = { Type::Number, 2.0 };
    Node start;
    start.ID = 1;
    start.Kind = "Event.Start";
    old.Nodes.push_back(start);
    auto j = old.Serialize();
    j["Version"] = 6;
    Graph loaded = Graph::Parse(j);
    CHECK(loaded.SourceVersion == 6 && loaded.Variables.at("Score").Default == 2.0 && !loaded.Variables.at("Score").Replicated);
    CHECK(loaded.Serialize()["Version"] == Graph::FormatVersion && !loaded.Serialize().contains("Rpcs"));
    // Networking in an older file is refused.
    auto net = NetGraph().Serialize();
    CHECK(net["Version"] == Graph::FormatVersion && net["Rpcs"].size() == 2 && net["Variables"]["Total"]["Replicated"] == true);
    auto older = net;
    older["Version"] = 6;
    bool refused = false;
    try
    {
        Graph::Parse(older);
    }
    catch (const std::exception&)
    {
        refused = true;
    }
    CHECK(refused);
    Graph back = Graph::Parse(net);
    CHECK(back.Rpcs == NetGraph().Rpcs && back.Variables.at("Total").Replicated);
    // Validation: an unknown RPC, the wrong call node for its kind, a duplicate handler, Event.Rep of a plain
    // variable, a reserved parameter name.
    Graph bad = NetGraph();
    bad.Nodes.push_back(N(50, "Net.CallServerRpc", "Nope"));
    bad.Nodes.push_back(N(51, "Net.CallServerRpc", "Shout"));
    bad.Nodes.push_back(N(52, "Event.Rpc", "Add"));
    bad.Nodes.push_back(N(53, "Event.Rep", "Reps"));
    bad.Rpcs["Bad"].Params = { { "Sender", Type::Number, 0.0 } };
    std::string all;
    for (const auto& d : bad.Validate()) all += d.Message + "\n";
    CHECK(all.find("Unknown RPC") != std::string::npos && all.find("use Net.CallMulticastRpc") != std::string::npos && all.find("more than one Event.Rpc") != std::string::npos &&
          all.find("no replicated variable") != std::string::npos && all.find("reserved parameter in RPC Bad") != std::string::npos);
    // The RPC's parameters are the nodes' pins.
    Node call = N(60, "Net.CallMulticastRpc", "Shout");
    auto pins = NetGraph().Describe(call);
    CHECK(pins.Inputs.size() == 3 && pins.Inputs.back().Name == "Text" && pins.Inputs.back().Kind == Type::String);
    Node handler = N(61, "Event.Rpc", "Add");
    pins = NetGraph().Describe(handler);
    CHECK(pins.Outputs.size() == 3 && pins.Outputs[1].Name == "Sender" && pins.Outputs[2].Name == "Amount");
    // The bytecode cook keeps RPCs and the replicated flag.
    auto compiled = Bytecode::Compile(NetGraph());
    CHECK(compiled.Ok);
    Program program;
    std::string error;
    CHECK(Bytecode::Read(compiled.Bytes.data(), compiled.Bytes.size(), program, error));
    CHECK(program.Runnable.Rpcs == NetGraph().Rpcs && program.Runnable.Variables.at("Total").Replicated && !program.Runnable.Variables.at("Reps").Replicated);
}
