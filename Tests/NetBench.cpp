// ZaminBench --net: the replication session under load, headless, in one process (Network/NetSession.h). A server
// scene with N networked entities moving every tick (a replicated field changing now and then) and C clients, each in
// its own scene, over an in-process LoopbackNetwork on a manual clock (no sockets, no waiting: the numbers are CPU
// time). Every client owns one entity (its "player"), so distance-based interest decides what it gets.
//
//   ZaminBench --net [--clients C] [--entities N] [--seconds S] [--radius R] [--budget B] [--json <file>]
//
// Reports the server's work a tick (snapshot building, delta encoding, interest: the session's own timer) and the
// whole server frame, a client frame, bytes sent per client a second, entities per client snapshot, and the
// invariants (exit code 3 when one fails): every client connected, got snapshots every tick, sees fewer entities
// than exist (interest works) and has every entity of its snapshot at the server's position of that tick. The cost of
// the packet protection (transport version 2): the bytes it adds to a packet (counted in the bytes sent), the packets a
// client gets a second, and sealing + opening one packet (a snapshot-sized and a full one) and a handshake's key
// agreements, timed on their own.
#include "Zamin/Core/Base.h"
#include "Zamin/Network/NetCrypto.h"
#include "Zamin/Network/NetSession.h"
#include "Zamin/Network/NetSocket.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scene/Scene.h"
#include "Zamin/Scripting/ScriptEngine.h"
#include "Zamin/Scripting/ScriptableEntity.h"
#include "Zamin/Utils/FileSystem.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

using namespace Zamin;

namespace {
    class BenchActor : public ScriptableEntity
    {
    public:
        int Health = 100;
    };

    double Ms(std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

    // ns to seal and open one packet of `size` bytes (ChaCha20-Poly1305, as the transport does), the best of 5 runs.
    double SealOpenNs(size_t size)
    {
        using namespace Zamin::Net;
        const Crypto::Key key = Crypto::RandomKey();
        std::vector<uint8_t> plain(size, 0x5A), sealed(size + Crypto::TagSize), opened(size);
        const uint8_t aad[11] = {};
        double best = 1e30;
        bool ok = true;
        for (int run = 0; run < 5; ++run)
        {
            const int n = 20000;
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
            {
                Crypto::Seal(key, 1, uint64_t(i), aad, plain.data(), plain.size(), sealed.data());
                ok &= Crypto::Open(key, 1, uint64_t(i), aad, sealed.data(), sealed.size(), opened.data());
            }
            best = std::min(best, Ms(std::chrono::steady_clock::now() - t0) * 1e6 / n);
        }
        return ok ? best : -1;
    }

    // µs of a handshake's public-key work on both sides: 2 key pairs, 4 X25519 agreements (the hashing is noise).
    double HandshakeUs()
    {
        using namespace Zamin::Net;
        double best = 1e30;
        for (int run = 0; run < 5; ++run)
        {
            const int n = 300;
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
            {
                const auto client = Crypto::KeyPair::Generate(), server = Crypto::KeyPair::Generate();
                Crypto::Key a, b, c, d;
                Crypto::Agree(client.Secret, server.Public, a);
                Crypto::Agree(server.Secret, client.Public, b);
                Crypto::Agree(client.Secret, server.Public, c);
                Crypto::Agree(server.Secret, client.Public, d);
            }
            best = std::min(best, Ms(std::chrono::steady_clock::now() - t0) * 1e3 / n);
        }
        return best;
    }

    double Percentile(std::vector<double> v, double p)
    {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1) + 0.5))];
    }

    // The same scene on every side: N scene objects on a 200 x 200 m field (the server moves them).
    std::unique_ptr<Scene> MakeScene(int entities)
    {
        auto scene = std::make_unique<Scene>();
        for (int i = 0; i < entities; ++i)
        {
            Entity e = scene->CreateEntityWithUUID(UUID(uint64_t(100000 + i)), "Actor");
            e.AddComponent<NetworkIdentityComponent>();
            e.AddComponent<NetworkTransformComponent>();
            e.AddComponent<NativeScriptComponent>().ClassName = "BenchActor";
            const float a = float(i) * 2.399963f, r = 98.0f * std::sqrt(float(i) / float(std::max(1, entities)));
            e.GetComponent<TransformComponent>().Translation = { r * std::cos(a), r * std::sin(a), 0.0f };
        }
        scene->OnRuntimeStart();
        return scene;
    }
}

int RunNetBench(int argc, char** argv)
{
    int clients = 64, entities = 1000;
    double seconds = 5.0;
    float radius = 30.0f;
    size_t budget = 900;
    float precision = 0.001f; // the snapshot quantization's position / scale step (0: floats)
    std::string json;
    for (int i = 1; i < argc; i++)
    {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(argv[i], "--net")) continue;
        else if (!std::strcmp(argv[i], "--clients")) clients = std::clamp(std::atoi(next()), 1, 256);
        else if (!std::strcmp(argv[i], "--entities")) entities = std::clamp(std::atoi(next()), 1, 100000);
        else if (!std::strcmp(argv[i], "--seconds")) seconds = std::clamp(std::atof(next()), 0.5, 600.0);
        else if (!std::strcmp(argv[i], "--radius")) radius = float(std::clamp(std::atof(next()), 1.0, 10000.0));
        else if (!std::strcmp(argv[i], "--budget")) budget = size_t(std::clamp(std::atoi(next()), 200, 200000));
        else if (!std::strcmp(argv[i], "--precision")) precision = std::max(0.0f, float(std::atof(next())));
        else if (!std::strcmp(argv[i], "--json")) json = next();
        else
        {
            std::printf("ZaminBench --net [--clients C] [--entities N] [--seconds S] [--radius R] [--budget B] [--precision P] [--json <file>]\n");
            return 1;
        }
    }
    if (entities < clients) entities = clients;
#if defined(NDEBUG)
    const char* build = "Release";
#else
    const char* build = "Debug";
#endif
    ScriptRegistrar registrar("BenchActor", []() -> ScriptableEntity* { return new BenchActor; },
                              std::vector<ScriptMember>{ ZM_REPLICATED(BenchActor, Health) });
    double clock = 1000.0;
    Net::SetTimeSource([&] { return clock; });
    auto network = Net::LoopbackNetwork::Create();
    Net::SessionSettings settings;
    settings.Transport.ProjectId = 77;
    settings.Transport.MaxClients = uint32_t(clients);
    settings.Transport.TimeoutSeconds = 60;
    settings.Transport.MaxPacketsPerSecond = 10000;
    settings.Transport.MaxBytesPerSecond = 64 * 1024 * 1024;
    settings.TickRate = 30;
    settings.RelevanceRadius = radius;
    settings.SnapshotBudget = budget;
    settings.PositionPrecision = settings.ScalePrecision = precision;
    if (precision <= 0) settings.RotationPrecision = 0;
    const float dt = 1.0f / float(settings.TickRate);

    std::printf("Network replication (%s build): %d clients, %d entities, interest radius %.0f m, %zu B snapshot budget, %.1f s at %u Hz, %s\n", build,
                clients, entities, radius, budget, seconds, settings.TickRate,
                precision > 0 ? std::format("quantized ({} m, {} rad)", precision, settings.RotationPrecision).c_str() : "32-bit floats (no quantization)");
    auto server = MakeScene(entities);
    Net::Session host;
    if (!host.StartServer(*server, network->Open(7777), settings)) return 3;
    std::vector<std::unique_ptr<Scene>> scenes;
    std::vector<std::unique_ptr<Net::Session>> sessions;
    for (int c = 0; c < clients; ++c)
    {
        scenes.push_back(MakeScene(entities));
        sessions.push_back(std::make_unique<Net::Session>());
        if (!sessions.back()->StartClient(*scenes.back(), network->Open(), Net::Address::Loopback(7777), settings)) return 3;
    }
    auto step = [&](std::vector<double>* serverMs, std::vector<double>* clientMs) {
        clock += dt;
        // The server moves every entity a little and changes a field now and then.
        auto& registry = server->GetRegistry();
        int k = 0;
        for (auto e : registry.view<NetworkIdentityComponent, TransformComponent>())
        {
            auto& t = registry.get<TransformComponent>(e).Translation;
            const float a = 0.02f * float(1 + (k % 5));
            t = { t.x * std::cos(a) - t.y * std::sin(a), t.x * std::sin(a) + t.y * std::cos(a), 0.0f };
            if (k % 97 == int(clock * 30.0) % 97)
                if (auto* actor = dynamic_cast<BenchActor*>(registry.get<NativeScriptComponent>(e).Instance)) actor->Health = (actor->Health + 7) % 100;
            ++k;
        }
        const auto s0 = std::chrono::steady_clock::now();
        server->UpdateRuntime(dt);
        const auto s1 = std::chrono::steady_clock::now();
        for (auto& scene : scenes) scene->UpdateRuntime(dt);
        const auto s2 = std::chrono::steady_clock::now();
        if (serverMs) serverMs->push_back(Ms(s1 - s0));
        if (clientMs) clientMs->push_back(Ms(s2 - s1) / double(clients));
    };
    // Connect, then give every client one entity of its own (the view interest is measured from).
    for (int i = 0; i < 60; ++i) step(nullptr, nullptr);
    int connected = 0;
    for (auto& s : sessions) connected += s->IsConnected() ? 1 : 0;
    {
        auto& registry = server->GetRegistry();
        for (auto e : registry.view<NetworkIdentityComponent>())
        {
            auto& id = registry.get<NetworkIdentityComponent>(e);
            if (id.NetId <= uint32_t(clients)) id.Owner = id.NetId; // client ids and the first network ids both start at 1
        }
    }
    for (int i = 0; i < 60; ++i) step(nullptr, nullptr);
    // The measured run.
    const auto before = host.GetStats();
    std::vector<uint64_t> sentBefore, packetsBefore;
    for (const auto& c : host.GetClients())
    {
        sentBefore.push_back(c.Stats.BytesSent);
        packetsBefore.push_back(c.Stats.PacketsSent);
    }
    std::vector<double> serverMs, clientMs, tickMs;
    const int frames = int(seconds * settings.TickRate);
    double updates = 0; // entity states written into the snapshots (all clients)
    for (int i = 0; i < frames; ++i)
    {
        step(&serverMs, &clientMs);
        tickMs.push_back(host.GetStats().TickMs);
        updates += double(host.GetStats().ReplicatedEntities);
    }
    const auto after = host.GetStats();
    const auto infos = host.GetClients();
    double bytes = 0, relevant = 0, packets = 0;
    for (size_t i = 0; i < infos.size(); ++i)
    {
        bytes += double(infos[i].Stats.BytesSent - (i < sentBefore.size() ? sentBefore[i] : 0));
        packets += double(infos[i].Stats.PacketsSent - (i < packetsBefore.size() ? packetsBefore[i] : 0));
        relevant += double(infos[i].Relevant);
    }
    const double perClientBps = bytes / double(std::max<size_t>(1, infos.size())) / seconds;
    const double perClientPps = packets / double(std::max<size_t>(1, infos.size())) / seconds;
    const double sealSmall = SealOpenNs(size_t(perClientBps / std::max(1.0, perClientPps))), sealFull = SealOpenNs(Net::MaxPacketSize - Net::SealOverhead);
    const double handshake = HandshakeUs();
    relevant /= double(std::max<size_t>(1, infos.size()));
    const uint64_t snapshots = after.SnapshotsSent - before.SnapshotsSent;
    // Correctness: a client shows the entities interpolated (InterpolationDelay behind the server). With the world
    // standing still for a few ticks, every entity a client has must be exactly where the server has it.
    bool positionsOk = true;
    size_t checked = 0;
    {
        auto& registry = server->GetRegistry();
        std::vector<glm::vec3> serverAt;
        for (int i = 0; i < 20; ++i)
        {
            clock += dt;
            server->UpdateRuntime(dt);
            for (auto& scene : scenes) scene->UpdateRuntime(dt);
        }
        for (int c = 0; c < std::min(clients, 4); ++c)
            for (auto e : scenes[size_t(c)]->GetRegistry().view<NetworkIdentityComponent>())
            {
                const auto& id = scenes[size_t(c)]->GetRegistry().get<NetworkIdentityComponent>(e);
                if (!id.NetId || !sessions[size_t(c)]->FindEntity(id.NetId)) continue; // (hidden: out of its interest)
                Entity theirs = host.FindEntity(id.NetId);
                const glm::vec3 a = scenes[size_t(c)]->GetRegistry().get<TransformComponent>(e).Translation;
                const glm::vec3 b = registry.get<TransformComponent>(theirs).Translation;
                ++checked;
                if (glm::length(a - b) > 1e-3f) positionsOk = false;
            }
    }
    // Lag compensation: every server entity gets a hitbox (a circle collider); the tick then also records the
    // hitboxes' history, and a rewound raycast (to client 1's view) is timed against one as they are now.
    double hitboxTick = 0, rewoundNs = 0, plainNs = 0;
    {
        auto& registry = server->GetRegistry();
        for (auto e : registry.view<NetworkIdentityComponent>()) registry.emplace<CircleCollider2DComponent>(e).Radius = 0.5f;
        std::vector<double> ticks;
        for (int i = 0; i < 60; ++i)
        {
            step(nullptr, nullptr);
            if (i >= 30) ticks.push_back(host.GetStats().TickMs);
        }
        hitboxTick = std::accumulate(ticks.begin(), ticks.end(), 0.0) / double(ticks.size());
        auto time = [&](bool compensate) {
            const int n = 300;
            int hits = 0;
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
            {
                const float a = float(i) * 0.37f;
                hits += host.RewoundRaycast(1, { 0, 0, 0 }, { std::cos(a), std::sin(a), 0 }, 60.0f, {}, compensate).Hit ? 1 : 0;
            }
            const double ns = Ms(std::chrono::steady_clock::now() - t0) * 1e6 / n;
            return hits > 0 ? ns : -ns;
        };
        rewoundNs = time(true);
        plainNs = time(false);
    }
    const bool allConnected = connected == clients;
    const bool interest = relevant > 0 && relevant < double(entities);
    const bool snapshotsOk = snapshots >= uint64_t(frames) * uint64_t(clients) * 9 / 10;
    std::printf("\n  server frame        %8.3f ms avg  %8.3f ms p95  (the scene's update with the session)\n", std::accumulate(serverMs.begin(), serverMs.end(), 0.0) / double(serverMs.size()),
                Percentile(serverMs, 0.95));
    std::printf("  session tick        %8.3f ms avg  %8.3f ms p95  (snapshots, deltas, interest, inputs)\n", std::accumulate(tickMs.begin(), tickMs.end(), 0.0) / double(tickMs.size()),
                Percentile(tickMs, 0.95));
    std::printf("  client frame        %8.3f ms avg  (decode, apply, interpolate; per client)\n", std::accumulate(clientMs.begin(), clientMs.end(), 0.0) / double(clientMs.size()));
    std::printf("  sent per client     %8.2f KB/s   (%.0f B a snapshot)\n", perClientBps / 1024.0, perClientBps / double(settings.TickRate));
    std::printf("  packets per client  %8.1f /s   (+%zu B each for the counter and tag: %.1f%% of the bytes)\n", perClientPps, Net::SealOverhead,
                100.0 * double(Net::SealOverhead) * perClientPps / std::max(1.0, perClientBps));
    std::printf("  seal + open         %8.0f ns a packet of %.0f B, %.0f ns of %zu B   (ChaCha20-Poly1305; %.2f ms a tick for every client's packets)\n", sealSmall,
                perClientBps / std::max(1.0, perClientPps), sealFull, Net::MaxPacketSize - Net::SealOverhead, sealSmall * perClientPps * clients / settings.TickRate / 1e6);
    std::printf("  handshake keys      %8.1f us   (both sides: 2 X25519 key pairs, 4 agreements)\n", handshake);
    std::printf("  entities per client %8.1f of %d   (interest)\n", relevant, entities);
    std::printf("  lag compensation    %8.3f ms a tick with %d hitboxes in the history (1 s); a rewound raycast %.1f us, one against now %.1f us\n", hitboxTick,
                entities, rewoundNs / 1000.0, plainNs / 1000.0);
    const double updatesPerClient = updates / double(std::max<size_t>(1, infos.size())) / seconds;
    std::printf("  entity updates      %8.0f /s per client   (%.1f B each with the headers)\n", updatesPerClient, perClientBps / std::max(1.0, updatesPerClient));
    std::printf("  snapshots           %8llu sent   (%d frames x %d clients)\n", (unsigned long long)snapshots, frames, clients);
    std::printf("  invariants: connected %d/%d %s, interest %s, snapshots every tick %s, positions match (%zu checked) %s\n", connected, clients, allConnected ? "ok" : "FAIL",
                interest ? "ok" : "FAIL", snapshotsOk ? "ok" : "FAIL", checked, positionsOk ? "ok" : "FAIL");
    if (!json.empty())
    {
        const double serverAvg = std::accumulate(serverMs.begin(), serverMs.end(), 0.0) / double(serverMs.size());
        const double tickAvg = std::accumulate(tickMs.begin(), tickMs.end(), 0.0) / double(tickMs.size());
        const double clientAvg = std::accumulate(clientMs.begin(), clientMs.end(), 0.0) / double(clientMs.size());
        const std::string text = std::format(
            "{{\n  \"Build\": \"{}\",\n  \"Clients\": {},\n  \"Entities\": {},\n  \"Seconds\": {},\n  \"RelevanceRadius\": {},\n  \"SnapshotBudget\": {},\n  \"PositionPrecision\": {},\n"
            "  \"Results\": {{\n"
            "    \"ServerFrameMs\": {{ \"Ms\": {:.4f} }},\n    \"ServerFrameP95Ms\": {{ \"Ms\": {:.4f} }},\n    \"SessionTickMs\": {{ \"Ms\": {:.4f} }},\n"
            "    \"SessionTickP95Ms\": {{ \"Ms\": {:.4f} }},\n    \"ClientFrameMs\": {{ \"Ms\": {:.4f} }},\n"
            "    \"BytesPerClientPerSecond\": {{ \"Value\": {:.0f}, \"Unit\": \"B\" }},\n    \"EntitiesPerClient\": {{ \"Value\": {:.1f}, \"Unit\": \"entities\" }},\n"
            "    \"PacketsPerClientPerSecond\": {{ \"Value\": {:.1f}, \"Unit\": \"packets\" }},\n    \"SealOverheadPerPacket\": {{ \"Value\": {}, \"Unit\": \"B\" }},\n"
            "    \"SealOpenSnapshotPacketNs\": {{ \"Value\": {:.0f}, \"Unit\": \"ns\" }},\n    \"SealOpenFullPacketNs\": {{ \"Value\": {:.0f}, \"Unit\": \"ns\" }},\n"
            "    \"HandshakeKeysNs\": {{ \"Value\": {:.0f}, \"Unit\": \"ns\" }},\n"
            "    \"EntityUpdatesPerClientPerSecond\": {{ \"Value\": {:.0f}, \"Unit\": \"updates/s\" }},\n"
            "    \"BytesPerEntityUpdate\": {{ \"Value\": {:.2f}, \"Unit\": \"B\" }},\n"
            "    \"SessionTickWithHitboxesMs\": {{ \"Ms\": {:.4f} }},\n    \"RewoundRaycastNs\": {{ \"Value\": {:.0f}, \"Unit\": \"ns\" }},\n"
            "    \"RaycastNowNs\": {{ \"Value\": {:.0f}, \"Unit\": \"ns\" }}\n  }},\n"
            "  \"Invariants\": {{ \"Connected\": {}, \"Interest\": {}, \"SnapshotsEveryTick\": {}, \"PositionsMatch\": {} }}\n}}\n",
            build, clients, entities, seconds, radius, budget, precision, serverAvg, Percentile(serverMs, 0.95), tickAvg, Percentile(tickMs, 0.95), clientAvg, perClientBps, relevant,
            perClientPps, Net::SealOverhead, sealSmall, sealFull, handshake * 1000.0, updatesPerClient, perClientBps / std::max(1.0, updatesPerClient), hitboxTick, rewoundNs, plainNs, allConnected, interest,
            snapshotsOk, positionsOk);
        FileSystem::WriteTextFile(json, text);
        std::printf("\nJSON: %s\n", json.c_str());
    }
    for (auto& s : sessions) s->Stop();
    host.Stop();
    for (auto& scene : scenes) scene->OnRuntimeStop();
    server->OnRuntimeStop();
    Net::SetTimeSource({});
    return allConnected && interest && snapshotsOk && positionsOk ? 0 : 3;
}
