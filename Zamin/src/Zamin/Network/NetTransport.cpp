#include "Zamin/Network/NetTransport.h"

#include "Zamin/Network/NetCodec.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace Zamin::Net {

    namespace {
        // A connect request is padded to this size: the challenge it asks for is far smaller, so the server can
        // never be used to amplify traffic towards a spoofed address.
        constexpr size_t RequestSize = 256;
        constexpr double HandshakeRetry = 0.25;
        constexpr double ChallengeBucket = 5.0; // seconds a challenge token stays valid (plus the bucket before)
        // Sealed packets (Data, Disconnect): magic, type, the 64-bit counter (the nonce), then the sealed body.
        constexpr size_t SealedHeader = 2 + 1 + 8;
        // The nonce's first 32 bits: which key / which way (a key never seals twice with the same nonce).
        constexpr uint32_t ToServer = 1, ToClient = 2, Handshake = 3;
        // The ChallengeResponse's sealed part: resume id, resume proof, password proof.
        constexpr size_t ResponseSecrets = 4 + Crypto::KeySize * 2;

        void Header(Writer& w, PacketType type)
        {
            w.U16(PacketMagic);
            w.U8(uint8_t(type));
        }

        std::span<const uint8_t> Bytes(const Crypto::Key& key) { return { key.data(), key.size() }; }

        bool ReadKey(Reader& r, Crypto::Key& key) { return r.Bytes(key.data(), key.size()); }

        // What both sides hash into the handshake: the versions, the project, the client's nonce and key, the
        // server's identity. A proof or key made for another server, project or attempt does not fit.
        Crypto::Key Transcript(uint16_t transport, uint16_t protocol, uint64_t project, uint64_t nonce, const Crypto::Key& client, const Crypto::Key& server)
        {
            Writer w;
            w.Bytes("Zamin net v2", 12);
            w.U16(transport);
            w.U16(protocol);
            w.U64(project);
            w.U64(nonce);
            w.Bytes(client.data(), client.size());
            w.Bytes(server.data(), server.size());
            return Crypto::Hash({ std::span<const uint8_t>(w.Data()) });
        }

        Crypto::Key PasswordKey(const std::string& password)
        {
            static constexpr uint8_t label[] = "Zamin net password";
            return Crypto::Hash({ std::span<const uint8_t>(label, sizeof(label) - 1),
                                  std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(password.data()), password.size()) });
        }

        // The session's keys from the two agreements (identity and ephemeral) and the whole handshake.
        struct SessionKeys
        {
            Crypto::Key ToServer{}, ToClient{}, Accept{}, Resume{};
            uint64_t ConnectionKey = 0;
        };
        SessionKeys DeriveSession(const Crypto::Key& identityShared, const Crypto::Key& ephemeralShared, const Crypto::Key& transcript, const Crypto::Key& serverEphemeral)
        {
            const Crypto::Key handshake = Crypto::Hash({ Bytes(transcript), Bytes(serverEphemeral) });
            const Crypto::Key master = Crypto::Derive(Crypto::Hash({ Bytes(identityShared), Bytes(ephemeralShared) }), "session", Bytes(handshake));
            SessionKeys k;
            k.ToServer = Crypto::Derive(master, "to server");
            k.ToClient = Crypto::Derive(master, "to client");
            k.Accept = Crypto::Derive(master, "accept");
            k.Resume = Crypto::Derive(master, "resume");
            const Crypto::Key id = Crypto::Derive(master, "connection id");
            for (int i = 0; i < 8; ++i) k.ConnectionKey |= uint64_t(id[i]) << (8 * i);
            return k;
        }

        // A sealed packet: header (authenticated, clear), the body encrypted.
        void SealPacket(PacketType type, const Crypto::Key& key, uint32_t direction, uint64_t counter, const uint8_t* body, size_t size, std::vector<uint8_t>& out)
        {
            out.resize(SealedHeader + size + Crypto::TagSize);
            out[0] = uint8_t(PacketMagic & 0xFF);
            out[1] = uint8_t(PacketMagic >> 8);
            out[2] = uint8_t(type);
            for (int i = 0; i < 8; ++i) out[3 + i] = uint8_t(counter >> (8 * i));
            Crypto::Seal(key, direction, counter, { out.data(), SealedHeader }, body, size, out.data() + SealedHeader);
        }

        uint64_t SealedCounter(const std::vector<uint8_t>& data)
        {
            uint64_t counter = 0;
            for (int i = 0; i < 8; ++i) counter |= uint64_t(data[3 + i]) << (8 * i);
            return counter;
        }

        // Opens a sealed packet into `plain` after `prefix` bytes (left for the caller). False: too short, a replayed
        // counter (`replayed` set) or a tag that does not check out.
        bool OpenPacket(const std::vector<uint8_t>& data, const Crypto::Key& key, uint32_t direction, ReplayWindow& window, size_t prefix,
                        std::vector<uint8_t>& plain, bool& replayed)
        {
            replayed = false;
            if (data.size() < SealedHeader + Crypto::TagSize) return false;
            const uint64_t counter = SealedCounter(data);
            if (!window.Fresh(counter))
            {
                replayed = true;
                return false;
            }
            plain.resize(prefix + data.size() - SealedHeader - Crypto::TagSize);
            if (!Crypto::Open(key, direction, counter, { data.data(), SealedHeader }, data.data() + SealedHeader, data.size() - SealedHeader, plain.data() + prefix))
                return false;
            window.Accept(counter);
            return true;
        }

        // A Connection's packet sealed: its 11-byte header (magic, type, key) goes, the counter and the tag come.
        void SealConnectionPacket(const std::vector<uint8_t>& packet, const Crypto::Key& key, uint32_t direction, uint64_t counter, std::vector<uint8_t>& out)
        {
            SealPacket(PacketType::Data, key, direction, counter, packet.data() + SealedHeader, packet.size() - SealedHeader, out);
        }

        // An opened data packet back into the form Connection reads (its header with the connection's key).
        void ConnectionHeader(std::vector<uint8_t>& plain, uint64_t connectionKey)
        {
            plain[0] = uint8_t(PacketMagic & 0xFF);
            plain[1] = uint8_t(PacketMagic >> 8);
            plain[2] = uint8_t(PacketType::Data);
            for (int i = 0; i < 8; ++i) plain[3 + i] = uint8_t(connectionKey >> (8 * i));
        }

        DisconnectReason ReasonFrom(uint8_t value, DisconnectReason otherwise)
        {
            return value <= uint8_t(DisconnectReason::Last) ? DisconnectReason(value) : otherwise;
        }
    }

    const char* DisconnectReasonName(DisconnectReason reason)
    {
        switch (reason)
        {
            case DisconnectReason::None: return "none";
            case DisconnectReason::Graceful: return "disconnected";
            case DisconnectReason::Timeout: return "timed out";
            case DisconnectReason::WrongVersion: return "wrong protocol version";
            case DisconnectReason::WrongProject: return "wrong project";
            case DisconnectReason::ServerFull: return "server full";
            case DisconnectReason::Kicked: return "kicked";
            case DisconnectReason::RateLimited: return "rate limited";
            case DisconnectReason::Malformed: return "malformed packets";
            case DisconnectReason::HandshakeFailed: return "no answer from the server";
            case DisconnectReason::Replaced: return "replaced by a resumed session";
            case DisconnectReason::Shutdown: return "server shut down";
            case DisconnectReason::WrongPassword: return "wrong password";
            case DisconnectReason::ServerKeyMismatch: return "the server's key is not the pinned one (a man in the middle, or a new server identity)";
            case DisconnectReason::LoadTimeout: return "did not load the server's scene in time";
        }
        return "unknown";
    }

    // =================================================================== server
    ServerTransport::~ServerTransport() { Stop(); }

    bool ServerTransport::Start(std::unique_ptr<Socket> socket, const TransportSettings& settings)
    {
        Stop();
        if (!socket || !Crypto::Init()) return false;
        m_Socket = std::move(socket);
        m_Settings = settings;
        m_Identity = Crypto::IsZero(settings.ServerSecretKey) ? Crypto::KeyPair::Generate() : Crypto::KeyPair::FromSecret(settings.ServerSecretKey);
        m_TokenKey = Crypto::RandomKey();
        m_PasswordKey = settings.Password.empty() ? Crypto::Key{} : PasswordKey(settings.Password);
        m_Events.clear();
        m_Dormant.clear();
        return true;
    }

    void ServerTransport::Stop()
    {
        if (!m_Socket) return;
        std::vector<uint32_t> ids;
        for (const auto& [id, peer] : m_Peers) ids.push_back(id);
        for (uint32_t id : ids) Remove(Now(), id, DisconnectReason::Shutdown, true, false);
        m_Dormant.clear();
        m_Socket.reset();
    }

    Crypto::Key ServerTransport::Challenge(const Address& from, uint64_t nonce, int64_t bucket, const Crypto::Key& clientKey) const
    {
        Writer w;
        w.U32(from.Ip);
        w.U16(from.Port);
        w.U64(nonce);
        w.U64(uint64_t(bucket));
        w.Bytes(clientKey.data(), clientKey.size());
        return Crypto::Mac(m_TokenKey, w.Data());
    }

    void ServerTransport::Deny(const Address& to, uint64_t nonce, DisconnectReason reason)
    {
        Writer w;
        Header(w, PacketType::Deny);
        w.U64(nonce);
        w.U8(uint8_t(reason));
        m_Socket->Send(to, w.Data().data(), w.Size());
        ++m_Counters.Denied[size_t(reason) & 15];
    }

    void ServerTransport::SendAccept(const Peer& peer) { m_Socket->Send(peer.Addr, peer.AcceptPacket.data(), peer.AcceptPacket.size()); }

    void ServerTransport::Remove(double now, uint32_t id, DisconnectReason reason, bool notifyPeer, bool keepForResume)
    {
        auto found = m_Peers.find(id);
        if (found == m_Peers.end()) return;
        Peer& peer = found->second;
        if (notifyPeer && m_Socket)
        {
            const uint8_t body = uint8_t(reason);
            for (int i = 0; i < 3; ++i)
            {
                SealPacket(PacketType::Disconnect, peer.SendKey, ToClient, ++peer.SendCounter, &body, 1, m_Packet);
                m_Socket->Send(peer.Addr, m_Packet.data(), m_Packet.size());
            }
        }
        if (keepForResume) m_Dormant[id] = { peer.ResumeSecret, now + m_Settings.ResumeSeconds };
        if (auto byAddress = m_ByAddress.find(peer.Addr); byAddress != m_ByAddress.end() && byAddress->second == id) m_ByAddress.erase(byAddress);
        m_Peers.erase(found);
        TransportEvent e;
        e.Type = TransportEvent::Kind::Disconnected;
        e.Client = id;
        e.Reason = reason;
        e.Resumable = keepForResume;
        m_Events.push_back(std::move(e));
    }

    void ServerTransport::Kick(uint32_t client, DisconnectReason reason) { Remove(Now(), client, reason, true, false); }

    bool ServerTransport::Admit(double now, Peer& peer, size_t bytes)
    {
        // Token buckets: one second of burst at the configured rates.
        const double dt = std::max(0.0, now - peer.LastRefill);
        peer.LastRefill = now;
        peer.PacketTokens = std::min(m_Settings.MaxPacketsPerSecond, peer.PacketTokens + dt * m_Settings.MaxPacketsPerSecond);
        peer.ByteTokens = std::min(m_Settings.MaxBytesPerSecond, peer.ByteTokens + dt * m_Settings.MaxBytesPerSecond);
        if (peer.PacketTokens >= 1.0 && peer.ByteTokens >= double(bytes))
        {
            peer.PacketTokens -= 1.0;
            peer.ByteTokens -= double(bytes);
            // Over the limit until a whole second passes without a dropped packet.
            if (peer.OverLimitSince >= 0 && now - peer.LastDropped > 1.0) peer.OverLimitSince = -1;
            return true;
        }
        ++peer.RateLimited;
        ++m_Counters.RateLimited;
        peer.LastDropped = now;
        if (peer.OverLimitSince < 0) peer.OverLimitSince = now;
        return false;
    }

    void ServerTransport::HandleDatagram(double now, const Address& from, const std::vector<uint8_t>& data)
    {
        Reader r(data);
        const uint16_t magic = r.U16();
        const uint8_t type = r.U8();
        if (!r.Ok() || magic != PacketMagic)
        {
            ++m_Counters.BadDatagrams;
            return;
        }
        if (type == uint8_t(PacketType::Data) || type == uint8_t(PacketType::Disconnect))
        {
            auto byAddress = m_ByAddress.find(from);
            if (byAddress == m_ByAddress.end()) return; // not connected (or a forged source)
            Peer& peer = m_Peers.at(byAddress->second);
            // Authenticated first: a forged packet (a spoofed source) costs the client neither its rate budget
            // nor its malformed count.
            bool replayed = false;
            if (!OpenPacket(data, peer.ReceiveKey, ToServer, peer.Window, type == uint8_t(PacketType::Data) ? SealedHeader : 0, m_Plain, replayed))
            {
                ++(replayed ? peer.Replayed : peer.AuthFailed);
                ++(replayed ? m_Counters.Replayed : m_Counters.AuthFailed);
                return;
            }
            if (type == uint8_t(PacketType::Disconnect))
            {
                Remove(now, peer.Id, DisconnectReason::Graceful, false, false);
                return;
            }
            if (!Admit(now, peer, data.size())) return;
            ConnectionHeader(m_Plain, peer.Conn->GetKey());
            m_Delivered.clear();
            const uint64_t malformedBefore = peer.Conn->GetStats().MalformedPackets;
            if (!peer.Conn->ReadPacket(now, m_Plain.data(), m_Plain.size(), m_Delivered))
            {
                if (peer.Conn->GetStats().MalformedPackets > malformedBefore && ++peer.MalformedInRow > m_Settings.MaxMalformed)
                    Remove(now, peer.Id, DisconnectReason::Malformed, true, false);
                return;
            }
            peer.MalformedInRow = 0;
            for (auto& message : m_Delivered)
            {
                TransportEvent e;
                e.Type = TransportEvent::Kind::Message;
                e.Client = peer.Id;
                e.Payload = std::move(message);
                m_Events.push_back(std::move(e));
            }
            return;
        }
        if (type == uint8_t(PacketType::ConnectRequest))
        {
            const uint16_t transport = r.U16(), protocol = r.U16();
            const uint64_t project = r.U64(), nonce = r.U64();
            if (!r.Ok() || data.size() < RequestSize)
            {
                ++m_Counters.BadDatagrams;
                return;
            }
            // The versions first, where version 1 had them too: an old client is told why.
            if (transport != TransportVersion || protocol != m_Settings.ProtocolVersion) return Deny(from, nonce, DisconnectReason::WrongVersion);
            if (project != m_Settings.ProjectId) return Deny(from, nonce, DisconnectReason::WrongProject);
            Crypto::Key clientKey;
            if (!ReadKey(r, clientKey))
            {
                ++m_Counters.BadDatagrams;
                return;
            }
            // A client already connected from here (its accept was lost): accept again, no new state.
            if (auto byAddress = m_ByAddress.find(from); byAddress != m_ByAddress.end() && m_Peers.at(byAddress->second).Nonce == nonce)
                return SendAccept(m_Peers.at(byAddress->second));
            // Stateless and cheap (one HMAC): the expensive key agreement waits for a client that showed it gets
            // packets at its address.
            Writer w;
            Header(w, PacketType::Challenge);
            w.U64(nonce);
            const Crypto::Key token = Challenge(from, nonce, int64_t(std::floor(now / ChallengeBucket)), clientKey);
            w.Bytes(token.data(), token.size());
            w.Bytes(m_Identity.Public.data(), m_Identity.Public.size());
            m_Socket->Send(from, w.Data().data(), w.Size());
            return;
        }
        if (type == uint8_t(PacketType::ChallengeResponse)) return HandleResponse(now, from, data);
        ++m_Counters.BadDatagrams;
    }

    void ServerTransport::HandleResponse(double now, const Address& from, const std::vector<uint8_t>& data)
    {
        Reader r(data);
        r.Skip(3);
        const uint64_t nonce = r.U64();
        Crypto::Key token, clientKey;
        ReadKey(r, token);
        const uint16_t transport = r.U16(), protocol = r.U16();
        const uint64_t project = r.U64();
        ReadKey(r, clientKey);
        const size_t sealedAt = r.Position();
        if (!r.Ok() || r.Remaining() != ResponseSecrets + Crypto::TagSize)
        {
            ++m_Counters.BadDatagrams;
            return;
        }
        const int64_t bucket = int64_t(std::floor(now / ChallengeBucket));
        if (!Crypto::Equal(token, Challenge(from, nonce, bucket, clientKey)) && !Crypto::Equal(token, Challenge(from, nonce, bucket - 1, clientKey)))
        {
            ++m_Counters.BadDatagrams; // a forged / stale token: no state, no answer
            return;
        }
        if (transport != TransportVersion || protocol != m_Settings.ProtocolVersion) return Deny(from, nonce, DisconnectReason::WrongVersion);
        if (project != m_Settings.ProjectId) return Deny(from, nonce, DisconnectReason::WrongProject);
        if (auto byAddress = m_ByAddress.find(from); byAddress != m_ByAddress.end() && m_Peers.at(byAddress->second).Nonce == nonce)
            return SendAccept(m_Peers.at(byAddress->second)); // the accept was lost
        // The client's secrets, sealed with the agreement of its ephemeral key and our identity: only this server
        // can read them, and only a client that agreed with this server's key could have sealed them.
        const Crypto::Key transcript = Transcript(transport, protocol, project, nonce, clientKey, m_Identity.Public);
        Crypto::Key identityShared;
        uint8_t secrets[ResponseSecrets];
        if (!Crypto::Agree(m_Identity.Secret, clientKey, identityShared) ||
            !Crypto::Open(Crypto::Derive(identityShared, "response", Bytes(transcript)), Handshake, 0, { data.data(), sealedAt }, data.data() + sealedAt,
                          ResponseSecrets + Crypto::TagSize, secrets))
        {
            ++m_Counters.AuthFailed; // sealed for another server key (a man in the middle's), or changed on the way
            return;
        }
        Reader s(secrets, sizeof(secrets));
        const uint32_t resumeId = s.U32();
        Crypto::Key resumeProof, passwordProof;
        ReadKey(s, resumeProof);
        ReadKey(s, passwordProof);
        if (!m_Settings.Password.empty() && !Crypto::Equal(passwordProof, Crypto::Mac(m_PasswordKey, transcript)))
            return Deny(from, nonce, DisconnectReason::WrongPassword);
        if (auto byAddress = m_ByAddress.find(from); byAddress != m_ByAddress.end())
            Remove(now, byAddress->second, DisconnectReason::Replaced, false, true); // a new process on the same port (it may resume)
        // Resume: a dormant session, or a live one (the client came back from another address before its old
        // connection timed out), proven with the resume secret of that session (bound to this handshake).
        uint32_t id = 0;
        bool resumed = false;
        if (resumeId)
        {
            const Crypto::Key* secret = nullptr;
            auto dormant = m_Dormant.find(resumeId);
            auto live = m_Peers.find(resumeId);
            if (dormant != m_Dormant.end() && dormant->second.Expires >= now) secret = &dormant->second.ResumeSecret;
            else if (live != m_Peers.end()) secret = &live->second.ResumeSecret;
            if (secret && Crypto::Equal(resumeProof, Crypto::Mac(*secret, transcript)))
            {
                if (dormant != m_Dormant.end() && secret == &dormant->second.ResumeSecret) m_Dormant.erase(dormant);
                else
                {
                    Remove(now, resumeId, DisconnectReason::Replaced, true, false);
                    // The Disconnected event of the replaced connection is not a departure of the client: drop it.
                    if (!m_Events.empty() && m_Events.back().Type == TransportEvent::Kind::Disconnected && m_Events.back().Client == resumeId) m_Events.pop_back();
                }
                id = resumeId;
                resumed = true;
            }
            else
                ++m_Counters.ResumeRefused; // a stolen or stale id without the secret: a new session, not that one
        }
        if (m_Peers.size() >= m_Settings.MaxClients) return Deny(from, nonce, DisconnectReason::ServerFull);
        if (!id)
        {
            do id = m_NextId++;
            while (m_Peers.contains(id) || m_Dormant.contains(id) || id == 0);
        }
        // The session: a fresh ephemeral key of ours (forward secrecy: the identity key alone does not open it).
        const Crypto::KeyPair ephemeral = Crypto::KeyPair::Generate();
        Crypto::Key ephemeralShared;
        if (!Crypto::Agree(ephemeral.Secret, clientKey, ephemeralShared))
        {
            ++m_Counters.BadDatagrams;
            return;
        }
        const SessionKeys keys = DeriveSession(identityShared, ephemeralShared, transcript, ephemeral.Public);
        Peer peer;
        peer.Id = id;
        peer.Addr = from;
        peer.Nonce = nonce;
        peer.SendKey = keys.ToClient;
        peer.ReceiveKey = keys.ToServer;
        peer.ResumeSecret = keys.Resume;
        peer.Conn = std::make_unique<Connection>(keys.ConnectionKey, now);
        peer.ConnectedAt = now;
        peer.LastRefill = now;
        peer.PacketTokens = m_Settings.MaxPacketsPerSecond;
        peer.ByteTokens = m_Settings.MaxBytesPerSecond;
        Writer w;
        Header(w, PacketType::Accept);
        w.U64(nonce);
        w.Bytes(ephemeral.Public.data(), ephemeral.Public.size());
        const size_t clear = w.Size();
        uint8_t body[5] = { uint8_t(id), uint8_t(id >> 8), uint8_t(id >> 16), uint8_t(id >> 24), uint8_t(resumed ? 1 : 0) };
        w.Data().resize(clear + sizeof(body) + Crypto::TagSize);
        Crypto::Seal(keys.Accept, Handshake, 0, { w.Data().data(), clear }, body, sizeof(body), w.Data().data() + clear);
        peer.AcceptPacket = std::move(w.Data());
        m_ByAddress[from] = id;
        auto& stored = m_Peers[id] = std::move(peer);
        SendAccept(stored);
        if (resumed) ++m_Counters.Resumed;
        TransportEvent e;
        e.Type = TransportEvent::Kind::Connected;
        e.Client = id;
        e.Resumed = resumed;
        m_Events.push_back(std::move(e));
    }

    void ServerTransport::Update(double now)
    {
        if (!m_Socket) return;
        Address from;
        for (int i = 0; i < 100000 && m_Socket->Receive(from, m_Buffer); ++i) HandleDatagram(now, from, m_Buffer);
        std::vector<std::pair<uint32_t, DisconnectReason>> gone;
        for (const auto& [id, peer] : m_Peers)
        {
            if (now - peer.Conn->LastReceived() > m_Settings.TimeoutSeconds) gone.push_back({ id, DisconnectReason::Timeout });
            else if (peer.OverLimitSince >= 0 && now - peer.OverLimitSince > m_Settings.KickAfterSeconds) gone.push_back({ id, DisconnectReason::RateLimited });
        }
        for (auto [id, reason] : gone) Remove(now, id, reason, reason != DisconnectReason::Timeout, reason == DisconnectReason::Timeout);
        for (auto it = m_Dormant.begin(); it != m_Dormant.end();)
        {
            if (it->second.Expires >= now)
            {
                ++it;
                continue;
            }
            TransportEvent e;
            e.Type = TransportEvent::Kind::Expired;
            e.Client = it->first;
            m_Events.push_back(std::move(e));
            it = m_Dormant.erase(it);
        }
    }

    bool ServerTransport::Poll(TransportEvent& out)
    {
        if (m_Events.empty()) return false;
        out = std::move(m_Events.front());
        m_Events.pop_front();
        return true;
    }

    bool ServerTransport::Send(uint32_t client, const std::vector<uint8_t>& message, bool reliable)
    {
        auto found = m_Peers.find(client);
        return found != m_Peers.end() && found->second.Conn->Send(message, reliable);
    }

    void ServerTransport::Flush(double now)
    {
        if (!m_Socket) return;
        for (auto& [id, peer] : m_Peers)
            for (int i = 0; i < 512 && peer.Conn->WritePacket(now, m_Plain); ++i)
            {
                SealConnectionPacket(m_Plain, peer.SendKey, ToClient, ++peer.SendCounter, m_Packet);
                m_Socket->Send(peer.Addr, m_Packet.data(), m_Packet.size());
            }
    }

    std::vector<ClientInfo> ServerTransport::GetClients() const
    {
        std::vector<ClientInfo> out;
        for (const auto& [id, peer] : m_Peers) out.push_back({ id, peer.Addr, peer.ConnectedAt, peer.Conn->GetStats(), peer.RateLimited, peer.AuthFailed, peer.Replayed });
        return out;
    }

    const Connection* ServerTransport::GetConnection(uint32_t client) const
    {
        auto found = m_Peers.find(client);
        return found == m_Peers.end() ? nullptr : found->second.Conn.get();
    }

    // =================================================================== client
    ClientTransport::~ClientTransport() { Disconnect(); }

    bool ClientTransport::Connect(std::unique_ptr<Socket> socket, const Address& server, const TransportSettings& settings, uint32_t resumeId, const Crypto::Key& resumeSecret)
    {
        Disconnect();
        if (!socket || !server.IsValid() || !Crypto::Init()) return false;
        m_Socket = std::move(socket);
        m_Server = server;
        m_Settings = settings;
        m_ResumeId = resumeId;
        m_ResumeSecret = resumeSecret;
        m_ClientId = 0;
        m_TrustedKey = {};
        m_ServerKey = {};
        m_LastReason = DisconnectReason::None;
        return Reconnect();
    }

    void ClientTransport::SendDisconnect(DisconnectReason reason)
    {
        const uint8_t body = uint8_t(reason);
        for (int i = 0; i < 3; ++i)
        {
            SealPacket(PacketType::Disconnect, m_SendKey, ToServer, ++m_SendCounter, &body, 1, m_Packet);
            m_Socket->Send(m_Server, m_Packet.data(), m_Packet.size());
        }
    }

    void ClientTransport::Disconnect()
    {
        if (m_State == State::Connected && m_Socket && m_Conn) SendDisconnect(DisconnectReason::Graceful);
        m_State = State::Disconnected;
        m_Conn.reset();
        m_Socket.reset();
    }

    bool ClientTransport::Reconnect()
    {
        if (!m_Socket || !m_Server.IsValid()) return false;
        m_Nonce = Crypto::RandomU64();
        m_Ephemeral = Crypto::KeyPair::Generate(); // a new key every attempt: nothing of the last one is reused
        if (m_ClientId) m_ResumeId = m_ClientId;
        m_State = State::Requesting;
        m_Started = Now();
        m_LastHandshake = -1;
        m_Response.clear();
        m_Conn.reset();
        return true;
    }

    void ClientTransport::Fail(DisconnectReason reason)
    {
        const bool was = m_State != State::Disconnected;
        m_State = State::Disconnected;
        m_LastReason = reason;
        m_Conn.reset();
        if (!was) return;
        TransportEvent e;
        e.Type = TransportEvent::Kind::Disconnected;
        e.Client = m_ClientId;
        e.Reason = reason;
        m_Events.push_back(std::move(e));
    }

    void ClientTransport::SendRequest()
    {
        Writer w;
        Header(w, PacketType::ConnectRequest);
        w.U16(TransportVersion);
        w.U16(m_Settings.ProtocolVersion);
        w.U64(m_Settings.ProjectId);
        w.U64(m_Nonce);
        w.Bytes(m_Ephemeral.Public.data(), m_Ephemeral.Public.size());
        w.Data().resize(RequestSize, 0);
        m_Socket->Send(m_Server, w.Data().data(), w.Size());
    }

    void ClientTransport::HandleChallenge(double now, Reader& r)
    {
        Crypto::Key token, serverKey;
        ReadKey(r, token);
        ReadKey(r, serverKey);
        if (!r.Ok()) return;
        // The server's identity: the pinned key, else the one this transport trusted first (a reconnect).
        const Crypto::Key& expected = !Crypto::IsZero(m_Settings.PinnedServerKey) ? m_Settings.PinnedServerKey : m_TrustedKey;
        m_ServerKey = serverKey;
        if (!Crypto::IsZero(expected) && !Crypto::Equal(expected, serverKey)) return Fail(DisconnectReason::ServerKeyMismatch);
        const Crypto::Key transcript = Transcript(TransportVersion, m_Settings.ProtocolVersion, m_Settings.ProjectId, m_Nonce, m_Ephemeral.Public, serverKey);
        Crypto::Key identityShared;
        if (!Crypto::Agree(m_Ephemeral.Secret, serverKey, identityShared)) return; // a key of low order: not a server's
        m_Transcript = transcript;
        m_Shared = identityShared;
        Writer w;
        Header(w, PacketType::ChallengeResponse);
        w.U64(m_Nonce);
        w.Bytes(token.data(), token.size());
        w.U16(TransportVersion);
        w.U16(m_Settings.ProtocolVersion);
        w.U64(m_Settings.ProjectId);
        w.Bytes(m_Ephemeral.Public.data(), m_Ephemeral.Public.size());
        const size_t clear = w.Size();
        Writer secrets;
        const bool resume = m_ResumeId && !Crypto::IsZero(m_ResumeSecret);
        secrets.U32(resume ? m_ResumeId : 0);
        const Crypto::Key resumeProof = resume ? Crypto::Mac(m_ResumeSecret, transcript) : Crypto::Key{};
        const Crypto::Key passwordProof = m_Settings.Password.empty() ? Crypto::Key{} : Crypto::Mac(PasswordKey(m_Settings.Password), transcript);
        secrets.Bytes(resumeProof.data(), resumeProof.size());
        secrets.Bytes(passwordProof.data(), passwordProof.size());
        w.Data().resize(clear + ResponseSecrets + Crypto::TagSize);
        Crypto::Seal(Crypto::Derive(identityShared, "response", Bytes(transcript)), Handshake, 0, { w.Data().data(), clear }, secrets.Data().data(), ResponseSecrets,
                     w.Data().data() + clear);
        m_Response = std::move(w.Data());
        m_State = State::Responding;
        m_Socket->Send(m_Server, m_Response.data(), m_Response.size());
        m_LastHandshake = now;
    }

    void ClientTransport::HandleAccept(double now, const std::vector<uint8_t>& data, Reader& r)
    {
        Crypto::Key serverEphemeral;
        ReadKey(r, serverEphemeral);
        const size_t clear = r.Position();
        if (!r.Ok() || r.Remaining() != 5 + Crypto::TagSize) return;
        Crypto::Key ephemeralShared;
        if (!Crypto::Agree(m_Ephemeral.Secret, serverEphemeral, ephemeralShared)) return;
        const SessionKeys keys = DeriveSession(m_Shared, ephemeralShared, m_Transcript, serverEphemeral);
        uint8_t body[5];
        if (!Crypto::Open(keys.Accept, Handshake, 0, { data.data(), clear }, data.data() + clear, 5 + Crypto::TagSize, body))
        {
            ++m_Counters.AuthFailed; // not from the server whose key the challenge named
            return;
        }
        const uint32_t id = uint32_t(body[0]) | uint32_t(body[1]) << 8 | uint32_t(body[2]) << 16 | uint32_t(body[3]) << 24;
        if (id == 0) return;
        m_ClientId = id;
        m_ResumeId = id;
        m_ResumeSecret = keys.Resume;
        m_SendKey = keys.ToServer;
        m_ReceiveKey = keys.ToClient;
        m_SendCounter = 0;
        m_Window = {};
        m_TrustedKey = m_ServerKey; // trust on first use: a reconnect must meet the same server
        m_Ephemeral.Secret = {};    // forward secrecy: the session keys cannot be made again from what is kept
        m_Shared = {};
        m_Conn = std::make_unique<Connection>(keys.ConnectionKey, now);
        m_State = State::Connected;
        TransportEvent e;
        e.Type = TransportEvent::Kind::Connected;
        e.Client = id;
        e.Resumed = body[4] != 0;
        m_Events.push_back(std::move(e));
    }

    void ClientTransport::HandleSealed(double now, uint8_t type)
    {
        if (m_State != State::Connected || !m_Conn) return;
        bool replayed = false;
        if (!OpenPacket(m_Buffer, m_ReceiveKey, ToClient, m_Window, type == uint8_t(PacketType::Data) ? SealedHeader : 0, m_Plain, replayed))
        {
            ++(replayed ? m_Counters.Replayed : m_Counters.AuthFailed);
            return;
        }
        if (type == uint8_t(PacketType::Disconnect))
            return Fail(m_Plain.size() == 1 ? ReasonFrom(m_Plain[0], DisconnectReason::Graceful) : DisconnectReason::Graceful);
        ConnectionHeader(m_Plain, m_Conn->GetKey());
        m_Delivered.clear();
        if (!m_Conn->ReadPacket(now, m_Plain.data(), m_Plain.size(), m_Delivered)) return;
        for (auto& message : m_Delivered)
        {
            TransportEvent e;
            e.Type = TransportEvent::Kind::Message;
            e.Client = m_ClientId;
            e.Payload = std::move(message);
            m_Events.push_back(std::move(e));
        }
    }

    void ClientTransport::Update(double now)
    {
        if (!m_Socket || m_State == State::Disconnected) return;
        Address from;
        for (int i = 0; i < 100000 && m_State != State::Disconnected && m_Socket->Receive(from, m_Buffer); ++i)
        {
            if (from != m_Server) continue; // only the server talks to us
            Reader r(m_Buffer);
            const uint16_t magic = r.U16();
            const uint8_t type = r.U8();
            if (!r.Ok() || magic != PacketMagic) continue;
            if (type == uint8_t(PacketType::Data) || type == uint8_t(PacketType::Disconnect))
            {
                HandleSealed(now, type);
                continue;
            }
            const uint64_t nonce = r.U64();
            if (!r.Ok() || nonce != m_Nonce) continue;
            if (type == uint8_t(PacketType::Challenge) && m_State == State::Requesting)
                HandleChallenge(now, r);
            else if (type == uint8_t(PacketType::Accept) && m_State == State::Responding)
                HandleAccept(now, m_Buffer, r);
            else if (type == uint8_t(PacketType::Deny) && m_State != State::Connected)
            {
                const uint8_t reason = r.U8();
                Fail(r.Ok() ? ReasonFrom(reason, DisconnectReason::HandshakeFailed) : DisconnectReason::HandshakeFailed);
            }
        }
        if (m_State == State::Requesting || m_State == State::Responding)
        {
            if (now - m_Started > m_Settings.HandshakeSeconds) return Fail(DisconnectReason::HandshakeFailed);
            if (m_LastHandshake < 0 || now - m_LastHandshake >= HandshakeRetry)
            {
                if (m_State == State::Requesting) SendRequest();
                else m_Socket->Send(m_Server, m_Response.data(), m_Response.size());
                m_LastHandshake = now;
            }
        }
        else if (m_State == State::Connected && now - m_Conn->LastReceived() > m_Settings.TimeoutSeconds)
            Fail(DisconnectReason::Timeout);
    }

    bool ClientTransport::Poll(TransportEvent& out)
    {
        if (m_Events.empty()) return false;
        out = std::move(m_Events.front());
        m_Events.pop_front();
        return true;
    }

    bool ClientTransport::Send(const std::vector<uint8_t>& message, bool reliable) { return m_State == State::Connected && m_Conn && m_Conn->Send(message, reliable); }

    void ClientTransport::Flush(double now)
    {
        if (m_State != State::Connected || !m_Conn || !m_Socket) return;
        for (int i = 0; i < 512 && m_Conn->WritePacket(now, m_Plain); ++i)
        {
            SealConnectionPacket(m_Plain, m_SendKey, ToServer, ++m_SendCounter, m_Packet);
            m_Socket->Send(m_Server, m_Packet.data(), m_Packet.size());
        }
    }

}
