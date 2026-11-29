// Networking v3 (Network/NetSession.h, docs/Networking.md): the session across scene changes - the server's scene
// generations, clients loading them in the background and saying they are ready (a timeout for one that never is),
// late joiners and resumed clients getting the changed scene, additive scenes and DontDestroyOnLoad entities. Every
// side runs a SceneManager of its own over one LoopbackNetwork on a manual clock (the scene files are real: a temporary
// project's assets).
#include "TestAssertions.h"
#include "Zamin/Network/Net.h"
#include "Zamin/Network/NetCodec.h"
#include "Zamin/Network/NetSession.h"
#include "Zamin/Network/NetSocket.h"
#include "Zamin/Project/Project.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scene/Scene.h"
#include "Zamin/Scene/SceneManager.h"
#include "Zamin/Scene/SceneSerializer.h"
#include "Zamin/Scripting/EventBus.h"
#include "Zamin/Scripting/ScriptEngine.h"
#include "Zamin/Scripting/ScriptableEntity.h"
#include "Zamin/Scripting/Visual/VisualGraph.h"
#include "Zamin/Scripting/Visual/VisualGraphHost.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <thread>

using namespace Zamin;
using namespace Zamin::Net;

namespace {
    struct GameClock
    {
        double T = 5000.0;
        GameClock() { SetTimeSource([this] { return T; }); }
        ~GameClock() { SetTimeSource({}); }
    };

    // The networked scripts of these tests: a replicated score and an entity reference.
    class GameProbe : public ScriptableEntity
    {
    public:
        int Score = 0;
        EntityRef Target;
        int TargetNotes = 0;          // Target arrived (its notify): with the value it had then
        std::vector<uint64_t> TargetSeen;
        EntityRef Aimed, Seen;        // the last Aim (server RPC) / Spot (multicast) argument
        std::vector<EntityRef> Group; // the last Mark (server RPC) argument
        void OnTarget()
        {
            ++TargetNotes;
            TargetSeen.push_back(Target.ID);
        }
        void Aim(EntityRef target) { Aimed = target; }
        void Spot(EntityRef target) { Seen = target; }
        void Mark(std::vector<EntityRef> group) { Group = std::move(group); }
    };

    // What the game hears of the session (Net.ClientConnected / Net.SceneLoaded ...), on every side: "s" the server,
    // "c<id>" a client.
    struct Heard
    {
        std::string Side, Name;
        uint32_t Client = 0;
    };
    std::vector<Heard> g_Heard;
    class GameEvents : public ScriptableEntity
    {
    public:
        void OnMessage(const ScriptMessage& m) override
        {
            if (!m.Name.starts_with("Net.")) return;
            auto* session = Net::SessionOf(*this);
            const std::string side = !session || session->IsServer() ? "s" : "c" + std::to_string(session->GetLocalClient());
            g_Heard.push_back({ side, m.Name, m.Get<uint32_t>() });
        }
    };
    size_t CountHeard(const std::string& side, const std::string& name, uint32_t client)
    {
        return size_t(std::count_if(g_Heard.begin(), g_Heard.end(), [&](const Heard& h) { return h.Side == side && h.Name == name && h.Client == client; }));
    }

    std::vector<std::unique_ptr<ScriptRegistrar>> RegisterGameScripts()
    {
        std::vector<std::unique_ptr<ScriptRegistrar>> out;
        out.push_back(std::make_unique<ScriptRegistrar>("GameProbe", []() -> ScriptableEntity* { return new GameProbe; },
                                                        std::vector<ScriptMember>{ ZM_REPLICATED(GameProbe, Score), ZM_REPLICATED_NOTIFY(GameProbe, Target, OnTarget),
                                                                                  ZM_SERVER_RPC(GameProbe, Aim, "Target").AnyClient(), ZM_MULTICAST_RPC(GameProbe, Spot, "Target"),
                                                                                  ZM_SERVER_RPC(GameProbe, Mark, "Group").AnyClient() }));
        out.push_back(std::make_unique<ScriptRegistrar>("GameEvents", []() -> ScriptableEntity* { return new GameEvents; }, std::vector<ScriptMember>{}));
        return out;
    }
    GameProbe* GetProbe(Entity e)
    {
        auto* nsc = e ? e.TryGetComponent<NativeScriptComponent>() : nullptr;
        return nsc ? dynamic_cast<GameProbe*>(nsc->Instance) : nullptr;
    }

    // The scenes' Flow graph (format 8): Custom.Go loads the arena from the server (Net.ServerLoadScene);
    // Event.NetworkSceneLoaded counts the players it hears of and keeps the last one's client, generation and scene.
    Visual::Graph FlowGraph()
    {
        using namespace Visual;
        Graph g;
        g.Variables["Heard"] = { Type::Number, 0.0 };
        g.Variables["LastClient"] = { Type::Number, -1.0 };
        g.Variables["Gen"] = { Type::Number, -1.0 };
        g.Variables["Scene"] = { Type::String, std::string() };
        g.Variables["Started"] = { Type::Bool, false };
        auto node = [&](uint32_t id, const char* kind, Value inputs = Value::object()) {
            Node n;
            n.ID = id;
            n.Kind = kind;
            for (auto& [k, v] : inputs.items()) n.Inputs[k] = v;
            g.Nodes.push_back(n);
        };
        auto link = [&](uint32_t from, const char* output, uint32_t to, const char* input) { g.Links.push_back({ from, output, to, input }); };
        node(1, "Event.Custom", { { "Name", "Go" } });
        node(2, "Net.ServerLoadScene", { { "Path", "Scenes/Arena.zscene" }, { "Additive", false } });
        node(3, "Set.Bool", { { "Name", "Started" } });
        link(1, "Then", 2, "In");
        link(2, "Then", 3, "In");
        link(2, "Value", 3, "Value");
        node(4, "Event.NetworkSceneLoaded");
        node(5, "Set.Number", { { "Name", "LastClient" } });
        node(6, "Set.Number", { { "Name", "Gen" } });
        node(7, "Set.String", { { "Name", "Scene" } });
        node(8, "Get.Number", { { "Name", "Heard" } });
        node(9, "Add", { { "B", 1.0 } });
        node(10, "Set.Number", { { "Name", "Heard" } });
        link(4, "Then", 5, "In");
        link(4, "Client", 5, "Value");
        link(5, "Then", 6, "In");
        link(4, "Generation", 6, "Value");
        link(6, "Then", 7, "In");
        link(4, "Scene", 7, "Value");
        link(7, "Then", 10, "In");
        link(8, "Value", 9, "A");
        link(9, "Value", 10, "Value");
        return g;
    }
    Visual::Machine* Flow(SceneManager& manager)
    {
        Entity e = manager.GetActiveScene() ? manager.GetActiveScene()->FindEntityByName("Flow") : Entity();
        auto* nsc = e ? e.TryGetComponent<NativeScriptComponent>() : nullptr;
        auto* host = nsc ? dynamic_cast<VisualGraphHost*>(nsc->Instance) : nullptr;
        return host ? &host->VM : nullptr;
    }

    constexpr uint64_t LobbyBoard = 7101, ArenaBoard = 7201, ArenaFar = 7202, ExtraBanner = 7301;

    // One side of the game: its scene manager (a client without one cannot follow scene changes) and session.
    struct Side
    {
        std::unique_ptr<SceneManager> Manager;
        std::unique_ptr<Scene> Plain;
        std::unique_ptr<Session> Net = std::make_unique<Session>();
        glm::vec2 Input{ 0.0f };
        Scene& Active() { return Manager ? *Manager->GetActiveScene() : *Plain; }
        std::string SceneName() { return Manager ? Manager->GetActiveScene()->GetName() : Plain->GetName(); }
    };

    // A temporary project with the scenes Lobby, Arena and Extra (additive) and the prefabs Player (predicted) and
    // Keeper; the server starts in the Lobby.
    struct Game
    {
        GameClock clock;
        std::filesystem::path Root = std::filesystem::temp_directory_path() / ("zamin-netgame-" + std::to_string(uint64_t(UUID())));
        Ref<Project> Previous = Project::GetActive();
        std::vector<std::unique_ptr<ScriptRegistrar>> Registrars = RegisterGameScripts();
        std::shared_ptr<LoopbackNetwork> Net = LoopbackNetwork::Create();
        SessionSettings Settings;
        Side Server;
        std::vector<std::unique_ptr<Side>> Clients;
        static constexpr uint16_t Port = 7400;

        explicit Game(double loadTimeout = 10.0)
        {
            g_Heard.clear();
            std::filesystem::create_directories(Root / "Assets/Prefabs");
            std::filesystem::create_directories(Root / "Assets/Scenes");
            std::filesystem::create_directories(Root / "Assets/Scripts");
            Project::New();
            CHECK(Project::SaveActive(Root / "NetGame.zproject"));
            Scene author;
            auto player = author.CreateEntity("Player");
            player.AddComponent<NetworkIdentityComponent>();
            auto& nt = player.AddComponent<NetworkTransformComponent>();
            nt.Mode = NetworkTransformComponent::SyncMode::Predict;
            nt.MoveSpeed = 4.0f;
            player.AddComponent<CircleCollider2DComponent>().Radius = 0.5f;
            player.AddComponent<NativeScriptComponent>().ClassName = "GameProbe";
            CHECK(author.SavePrefab(player, Root / "Assets/Prefabs/Player.zprefab"));
            auto keeper = author.CreateEntity("Keeper");
            keeper.AddComponent<NetworkIdentityComponent>().AlwaysRelevant = true;
            keeper.AddComponent<NativeScriptComponent>().ClassName = "GameProbe";
            CHECK(author.SavePrefab(keeper, Root / "Assets/Prefabs/Keeper.zprefab"));
            auto pickup = author.CreateEntity("Pickup");
            pickup.AddComponent<NetworkIdentityComponent>();
            CHECK(author.SavePrefab(pickup, Root / "Assets/Prefabs/Pickup.zprefab"));
            CHECK(FlowGraph().Save(Root / "Assets/Scripts/Flow.zgraph"));
            WriteScene("Lobby", { { LobbyBoard, "LobbyBoard" } });
            WriteScene("Arena", { { ArenaBoard, "Board" }, { ArenaFar, "Far" } });
            WriteScene("Extra", { { ExtraBanner, "Banner" } }, false);
            Settings.Transport.ProjectId = 0x5A4E;
            Settings.Transport.TimeoutSeconds = 2.0;
            Settings.Transport.HandshakeSeconds = 1.0;
            Settings.Transport.ResumeSeconds = 5.0;
            Settings.TickRate = 30;
            Settings.RelevanceRadius = 15.0f;
            Settings.SceneLoadTimeout = loadTimeout;
            Server.Manager = std::make_unique<SceneManager>();
            CHECK(Server.Manager->Start(std::filesystem::path("Scenes/Lobby.zscene")));
            CHECK(Server.Net->StartServer(Server.Active(), Net->Open(Port), Settings));
            Server.Net->Follow(*Server.Manager);
            if (std::getenv("ZAMIN_NETGAME_LOG")) Server.Net->SetLogSink([](const std::string& t) { std::printf("server: %s\n", t.c_str()); });
        }
        ~Game()
        {
            for (auto& c : Clients) c->Net->Stop();
            Server.Net->Stop();
            for (auto& c : Clients)
            {
                if (c->Manager) c->Manager->Stop();
                else if (c->Plain) c->Plain->OnRuntimeStop();
            }
            Server.Manager->Stop();
            Clients.clear();
            Project::SetActive(Previous);
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
        // A scene file: its networked scene objects (a probe each) and the Rules entity that hears the events.
        void WriteScene(const std::string& name, const std::vector<std::pair<uint64_t, const char*>>& objects, bool rules = true)
        {
            auto scene = CreateRef<Scene>();
            scene->SetName(name);
            for (const auto& [uuid, tag] : objects)
            {
                auto e = scene->CreateEntityWithUUID(UUID(uuid), tag);
                e.AddComponent<NetworkIdentityComponent>().AlwaysRelevant = true;
                e.AddComponent<NativeScriptComponent>().ClassName = "GameProbe";
                if (uuid == ArenaFar) e.GetComponent<TransformComponent>().Translation = { 500, 0, 0 };
            }
            if (rules)
            {
                scene->CreateEntity("Rules").AddComponent<NativeScriptComponent>().ClassName = "GameEvents";
                auto& flow = scene->CreateEntity("Flow").AddComponent<NativeScriptComponent>();
                flow.ClassName = "Zamin.VisualGraph";
                flow.Fields["Graph"].Set(std::string("Scripts/Flow.zgraph"));
            }
            CHECK(SceneSerializer(scene).Serialize(Root / "Assets/Scenes" / (name + ".zscene")));
        }
        Side& AddClient(const ConditionerSettings& c = {}, uint32_t resumeId = 0, const Crypto::Key& token = {}, bool manager = true, const char* start = "Scenes/Lobby.zscene")
        {
            auto side = std::make_unique<Side>();
            if (manager)
            {
                side->Manager = std::make_unique<SceneManager>();
                CHECK(side->Manager->Start(std::filesystem::path(start)));
            }
            else
            {
                side->Plain = std::make_unique<Scene>();
                side->Plain->OnRuntimeStart();
            }
            std::unique_ptr<Socket> socket = Net->Open();
            if (c.Enabled) socket = std::make_unique<LinkConditioner>(std::move(socket), c);
            Side* raw = side.get();
            side->Net->SetInputSource([raw](Entity) { return raw->Input; });
            CHECK(side->Net->StartClient(side->Active(), std::move(socket), Address::Loopback(Port), Settings, resumeId, token));
            if (side->Manager) side->Net->Follow(*side->Manager);
            if (std::getenv("ZAMIN_NETGAME_LOG")) side->Net->SetLogSink([n = Clients.size()](const std::string& t) { std::printf("client%zu: %s\n", n, t.c_str()); });
            Clients.push_back(std::move(side));
            return *Clients.back();
        }
        static void Frame(Side& side, float dt)
        {
            if (side.Manager)
            {
                side.Manager->UpdateAsyncLoads(4.0f);
                side.Manager->UpdateScenes(dt);
                side.Manager->ProcessRequests();
            }
            else if (side.Plain) side.Plain->UpdateRuntime(dt);
        }
        bool Loading() const
        {
            auto busy = [](const Side& s) { return s.Manager && !s.Manager->GetAsyncOperations().empty(); };
            return busy(Server) || std::any_of(Clients.begin(), Clients.end(), [&](const auto& c) { return busy(*c); });
        }
        void Step(int frames = 1, float dt = 1.0f / 60.0f)
        {
            for (int f = 0; f < frames; ++f)
            {
                clock.T += dt;
                for (auto& c : Clients) Frame(*c, dt);
                Frame(Server, dt);
                if (Loading()) std::this_thread::sleep_for(std::chrono::microseconds(300)); // (the reading worker)
            }
        }
        // Frames until `done` (at most `frames`); false when it never was.
        bool StepUntil(const std::function<bool()>& done, int frames = 600)
        {
            for (int f = 0; f < frames; ++f)
            {
                if (done()) return true;
                Step();
            }
            return done();
        }
        bool AllReady()
        {
            const auto clients = Server.Net->GetClients();
            return Server.Net->IsSceneReady() && !clients.empty() &&
                   std::all_of(clients.begin(), clients.end(), [&](const SessionClient& c) { return c.Ready && c.ReadyGeneration == Server.Net->GetSceneGeneration(); });
        }
        Entity Player(uint32_t client) { return Server.Net->Spawn("Prefabs/Player.zprefab", { float(client) * 2.0f, 0, 0 }, client); }
        uint32_t NetIdOf(Entity e) { return e ? e.GetComponent<NetworkIdentityComponent>().NetId : 0; }
    };
    glm::vec3 Where(Entity e) { return e ? e.GetComponent<TransformComponent>().Translation : glm::vec3(-9999); }
}

// ------------------------------------------------------------------ networked scene changes
TEST(NetSceneChangeLoadsOnEveryClientAndWaitsForTheirReady)
{
    Game g;
    auto& a = g.AddClient();
    auto& b = g.AddClient();
    CHECK(g.StepUntil([&] { return g.AllReady() && g.Server.Net->GetClients().size() == 2; }));
    const uint32_t ida = a.Net->GetLocalClient(), idb = b.Net->GetLocalClient();
    // The game hears of a client once it has the server's scenes (here: at once, the same start scene).
    g.Step(5);
    CHECK(CountHeard("s", "Net.ClientConnected", ida) == 1 && CountHeard("s", "Net.ClientConnected", idb) == 1);
    CHECK(g.Server.Net->GetSceneGeneration() == 0 && a.Net->GetSceneGeneration() == 0);
    // A networked entity the server keeps across scene changes (DontDestroyOnLoad on the server: on the clients too).
    Entity keeper = g.Server.Net->Spawn("Prefabs/Keeper.zprefab", { 1, 2, 0 });
    GetProbe(keeper)->Score = 5;
    g.Server.Manager->DontDestroyOnLoad(keeper);
    g.Step(20);
    keeper = g.Server.Manager->FindEntityByName("Keeper");
    const uint32_t keeperId = g.NetIdOf(keeper);
    CHECK(keeper && keeperId && g.Server.Manager->IsDontDestroyOnLoadScene(keeper.GetScene()));
    for (Side* c : { &a, &b })
    {
        Entity copy = c->Net->FindEntity(keeperId);
        CHECK(copy && GetProbe(copy) && GetProbe(copy)->Score == 5 && c->Manager->IsDontDestroyOnLoadScene(copy.GetScene()));
    }
    const uint32_t lobbyBoard = g.NetIdOf(g.Server.Manager->FindEntityByUUID(UUID(LobbyBoard)));
    CHECK(lobbyBoard && a.Net->FindEntity(lobbyBoard));

    // The server changes the scene: generation 1; the clients load it, nothing of it reaches them before they are ready.
    std::string error;
    CHECK(!a.Net->LoadScene("Scenes/Arena.zscene", LoadSceneMode::Single, &error) && !error.empty()); // a client cannot
    CHECK(!g.Server.Net->LoadScene("../Arena.zscene", LoadSceneMode::Single, &error));
    CHECK(!g.Server.Net->LoadScene("Scenes/Missing.zscene", LoadSceneMode::Single, &error));
    CHECK(g.Server.Net->LoadScene("Scenes/Arena.zscene", LoadSceneMode::Single, &error));
    CHECK(g.Server.Net->GetSceneGeneration() == 1 && !g.Server.Net->IsSceneReady());
    uint64_t snapshotsA = UINT64_MAX;
    bool sawLoading = false, snapshotBeforeReady = false;
    CHECK(g.StepUntil([&] {
        // From the moment it knows of the change until it is ready: no snapshot is taken.
        if (a.Net->GetSceneLoad().Loading)
        {
            sawLoading |= a.Net->GetSceneLoad().Path == "Scenes/Arena.zscene";
            if (snapshotsA == UINT64_MAX) snapshotsA = a.Net->GetStats().SnapshotsReceived;
            snapshotBeforeReady |= a.Net->GetStats().SnapshotsReceived != snapshotsA;
        }
        return g.AllReady() && a.Net->IsSceneReady() && b.Net->IsSceneReady();
    }));
    CHECK(sawLoading && !snapshotBeforeReady);
    CHECK(g.Server.SceneName() == "Arena" && a.SceneName() == "Arena" && b.SceneName() == "Arena");
    CHECK(a.Net->GetSceneGeneration() == 1 && b.Net->GetSceneGeneration() == 1 && a.Net->GetStats().SceneChanges == 1);
    CHECK(g.Server.Net->GetStats().SceneChanges == 1 && g.Server.Net->GetStats().LastSceneLoadMs >= 0);
    for (const auto& c : g.Server.Net->GetClients()) CHECK(c.Ready && c.ReadyGeneration == 1 && c.LoadMs > 0);
    // The game hears it: the server once per client, each client once; no second "connected".
    g.Step(30);
    CHECK(CountHeard("s", "Net.SceneLoaded", ida) == 1 && CountHeard("s", "Net.SceneLoaded", idb) == 1);
    CHECK(CountHeard("c" + std::to_string(ida), "Net.SceneLoaded", ida) == 1 && CountHeard("c" + std::to_string(idb), "Net.SceneLoaded", idb) == 1);
    CHECK(CountHeard("s", "Net.ClientConnected", ida) == 1);
    // The new scene's objects are replicated; the lobby's are gone; the kept entity lives on with its network id.
    Entity board = g.Server.Manager->FindEntityByUUID(UUID(ArenaBoard));
    CHECK(board && GetProbe(board));
    GetProbe(board)->Score = 9;
    g.Step(20);
    CHECK(a.Net->FindEntity(g.NetIdOf(board)) && GetProbe(a.Net->FindEntity(g.NetIdOf(board)))->Score == 9);
    CHECK(!a.Net->FindEntity(lobbyBoard) && !a.Manager->FindEntityByUUID(UUID(LobbyBoard)));
    CHECK(g.Server.Manager->FindEntityByName("Keeper") && g.NetIdOf(g.Server.Manager->FindEntityByName("Keeper")) == keeperId);
    Entity keptA = a.Net->FindEntity(keeperId);
    CHECK(keptA && GetProbe(keptA)->Score == 5 && a.Manager->FindEntitiesWithTag("Keeper").size() <= 1);
    // Players in the new scene: predicted movement works as before.
    Entity pa = g.Player(ida);
    g.Step(20);
    a.Input = { 1, 0 };
    g.Step(30);
    a.Input = { 0, 0 };
    g.Step(40);
    Entity mine = a.Net->OwnedEntity(ida);
    CHECK(mine && Where(pa).x > 2.5f && glm::length(Where(mine) - Where(pa)) < 1e-3f);

    // An additive scene: loaded next to the arena on every side, then closed on every side.
    CHECK(g.Server.Net->LoadScene("Scenes/Extra.zscene", LoadSceneMode::Additive, &error));
    CHECK(!g.Server.Net->LoadScene("Scenes/Extra.zscene", LoadSceneMode::Additive, &error)); // already there
    CHECK(g.StepUntil([&] { return g.AllReady() && a.Net->IsSceneReady() && b.Net->IsSceneReady() && a.Net->GetSceneGeneration() == 2; }));
    CHECK(a.Manager->GetSceneCount() == 2 && a.Manager->GetActiveScene()->GetName() == "Arena" && a.Manager->GetSceneByName("Extra"));
    const uint32_t banner = g.NetIdOf(g.Server.Manager->FindEntityByUUID(UUID(ExtraBanner)));
    g.Step(10);
    CHECK(banner && a.Net->FindEntity(banner) && b.Net->FindEntity(banner) && a.Net->FindEntity(g.NetIdOf(board)));
    CHECK(g.Server.Net->GetScenes().size() == 2 && g.Server.Net->GetScenes()[1].Additive && a.Net->GetScenes() == g.Server.Net->GetScenes());
    CHECK(g.Server.Net->UnloadScene("Scenes/Extra.zscene", &error));
    CHECK(g.StepUntil([&] { return g.AllReady() && a.Net->GetSceneGeneration() == 3 && b.Net->GetSceneGeneration() == 3; }));
    g.Step(10);
    CHECK(a.Manager->GetSceneCount() == 1 && !a.Manager->GetSceneByName("Extra") && !a.Net->FindEntity(banner) && a.Net->FindEntity(g.NetIdOf(board)));
    // The server's game loading a scene by itself (a script's LoadScene) is followed too: the arena again (a round).
    g.Server.Manager->LoadScene(std::filesystem::path("Scenes/Arena.zscene"));
    CHECK(g.StepUntil([&] { return g.AllReady() && a.Net->GetSceneGeneration() == 4 && b.Net->GetSceneGeneration() == 4; }));
    CHECK(a.Net->GetStats().SceneChanges == 4 && g.Server.Net->GetScenes().front().Generation == 4);
    g.Step(10);
    CHECK(a.Net->FindEntity(g.NetIdOf(g.Server.Manager->FindEntityByUUID(UUID(ArenaBoard)))) && !a.Net->OwnedEntity(ida)); // the round's players went
    CHECK(a.Net->FindEntity(keeperId) && b.Net->FindEntity(keeperId));
}

TEST(NetSceneChangeKicksAClientThatNeverBecomesReady)
{
    Game g(2.0);
    auto& good = g.AddClient();
    // A client without a scene manager has the start scene but cannot follow a change: it never becomes ready.
    auto& stuck = g.AddClient({}, 0, {}, false);
    CHECK(g.StepUntil([&] { return g.AllReady() && g.Server.Net->GetClients().size() == 2; }));
    const uint32_t stuckId = stuck.Net->GetLocalClient();
    std::string error;
    CHECK(g.Server.Net->LoadScene("Scenes/Arena.zscene", LoadSceneMode::Single, &error));
    const uint64_t before = stuck.Net->GetStats().SnapshotsReceived;
    // The good client is in after its load and gets snapshots; the stuck one gets none, and goes after 2 s.
    CHECK(g.StepUntil([&] { return good.Net->IsSceneReady() && good.Net->GetSceneGeneration() == 1; }));
    g.Step(20);
    const uint64_t goodSnapshots = good.Net->GetStats().SnapshotsReceived;
    g.Step(10);
    CHECK(good.Net->GetStats().SnapshotsReceived > goodSnapshots && stuck.Net->GetStats().SnapshotsReceived == before);
    CHECK(stuck.Net->GetSceneLoad().Loading && stuck.Net->IsConnected());
    CHECK(g.StepUntil([&] { return !stuck.Net->IsConnected(); }, 200));
    CHECK(stuck.Net->GetLastDisconnectReason() == DisconnectReason::LoadTimeout && !stuck.Net->IsReconnecting());
    CHECK(g.Server.Net->GetStats().LoadTimeouts == 1);
    g.Step(30);
    const auto clients = g.Server.Net->GetClients();
    CHECK(clients.size() == 1 && clients[0].Id == good.Net->GetLocalClient() && clients[0].Ready);
    CHECK(CountHeard("s", "Net.ClientDisconnected", stuckId) == 1);
    CHECK(std::string(DisconnectReasonName(DisconnectReason::LoadTimeout)).find("scene") != std::string::npos);
}

TEST(NetLateJoinerAndResumedClientGetTheChangedScene)
{
    Game g;
    auto& a = g.AddClient();
    CHECK(g.StepUntil([&] { return g.AllReady(); }));
    const uint32_t ida = a.Net->GetLocalClient();
    std::string error;
    CHECK(g.Server.Net->LoadScene("Scenes/Arena.zscene", LoadSceneMode::Single, &error));
    CHECK(g.StepUntil([&] { return g.AllReady() && a.Net->GetSceneGeneration() == 1; }));
    Entity pa = g.Player(ida);
    GetProbe(pa)->Score = 12;
    g.Step(30);
    // A late joiner starts in the lobby (its start scene) and is told the server's arena: it loads it first.
    auto& late = g.AddClient();
    CHECK(g.StepUntil([&] { return g.Server.Net->GetClients().size() == 2 && g.AllReady() && late.Net->IsSceneReady(); }));
    const uint32_t idl = late.Net->GetLocalClient();
    CHECK(late.SceneName() == "Arena" && late.Net->GetSceneGeneration() == 1);
    g.Step(20);
    CHECK(CountHeard("s", "Net.ClientConnected", idl) == 1 && CountHeard("s", "Net.SceneLoaded", idl) == 0); // a new client, not a change
    CHECK(late.Net->FindEntity(g.NetIdOf(pa)) && GetProbe(late.Net->FindEntity(g.NetIdOf(pa)))->Score == 12);
    // A scene object the server destroyed before the late joiner came: gone there too (not hidden).
    Entity far = g.Server.Manager->FindEntityByUUID(UUID(ArenaFar));
    g.Server.Net->Despawn(far);
    auto& later = g.AddClient();
    CHECK(g.StepUntil([&] { return g.Server.Net->GetClients().size() == 3 && g.AllReady() && later.Net->IsSceneReady(); }));
    g.Step(20);
    CHECK(!later.Manager->FindEntityByUUID(UUID(ArenaFar)) && later.Manager->FindEntityByUUID(UUID(ArenaBoard)));

    // The first client is killed (no goodbye) and a new process resumes its session: it starts in the lobby, loads
    // the arena, and has its player and client id back - no event of a new client or a scene change for it.
    const Crypto::Key token = a.Net->GetResumeSecret();
    const uint16_t port = a.Net->GetLocalAddress().Port;
    g.Net->SetBlocked(port, true);
    a.Net->Stop();
    g.Net->SetBlocked(port, false);
    auto& again = g.AddClient({}, ida, token);
    CHECK(g.StepUntil([&] { return again.Net->IsConnected() && again.Net->IsSceneReady() && again.Net->GetSceneGeneration() == 1; }));
    CHECK(again.Net->GetLocalClient() == ida && again.SceneName() == "Arena");
    g.Step(30);
    Entity mine = again.Net->OwnedEntity(ida);
    CHECK(mine && GetProbe(mine) && GetProbe(mine)->Score == 12);
    CHECK(CountHeard("s", "Net.ClientConnected", ida) == 1 && CountHeard("s", "Net.SceneLoaded", ida) == 1);
}

TEST(NetSceneGraphNodesChangeTheSceneAndHearItInFormat8)
{
    Game g;
    auto& a = g.AddClient();
    auto& b = g.AddClient();
    CHECK(g.StepUntil([&] { return g.AllReady() && g.Server.Net->GetClients().size() == 2; }));
    CHECK(Flow(*g.Server.Manager) && Flow(*a.Manager) && Flow(*g.Server.Manager)->Error().empty());
    // On a client the node does nothing (false): the server loads the scenes.
    Flow(*a.Manager)->Event("Custom.Go");
    g.Step(10);
    CHECK(Flow(*a.Manager)->Variables().at("Started") == false && g.Server.Net->GetSceneGeneration() == 0);
    // On the server: generation 1 for everyone; Event.NetworkSceneLoaded on the server once per client, on a client once.
    Flow(*g.Server.Manager)->Event("Custom.Go");
    CHECK(g.Server.Net->GetSceneGeneration() == 1);
    CHECK(g.StepUntil([&] { return g.AllReady() && a.Net->GetSceneGeneration() == 1 && b.Net->GetSceneGeneration() == 1; }));
    g.Step(30);
    Visual::Machine* server = Flow(*g.Server.Manager);
    CHECK(server && server->Error().empty() && g.Server.SceneName() == "Arena");
    CHECK(server->Variables().at("Heard") == 2.0 && server->Variables().at("Gen") == 1.0 && server->Variables().at("Scene") == "Scenes/Arena.zscene");
    const double last = server->Variables().at("LastClient").get<double>();
    CHECK(last == double(a.Net->GetLocalClient()) || last == double(b.Net->GetLocalClient()));
    for (Side* c : { &a, &b })
    {
        Visual::Machine* vm = Flow(*c->Manager);
        CHECK(vm && vm->Error().empty() && vm->Variables().at("Heard") == 1.0 && vm->Variables().at("LastClient") == double(c->Net->GetLocalClient()));
        CHECK(vm->Variables().at("Gen") == 1.0 && vm->Variables().at("Scene") == "Scenes/Arena.zscene");
    }
    // The node library has them under Networking.
    for (const char* kind : { "Net.ServerLoadScene", "Event.NetworkSceneLoaded" })
        CHECK(Visual::Catalog().contains(kind) && Visual::Catalog().at(kind).Category == "Networking");
}

TEST(NetGraphFormat8MigrationAndRefusal)
{
    using namespace Visual;
    // A format 7 file without the new nodes loads unchanged and is written back as format 8.
    Graph plain;
    plain.Variables["Joins"] = { Type::Number, 1.0 };
    plain.Variables["Joins"].Replicated = true;
    Node connected;
    connected.ID = 1;
    connected.Kind = "Event.ClientConnected";
    plain.Nodes.push_back(connected);
    auto j = plain.Serialize();
    CHECK(j["Version"] == 8 && Graph::FormatVersion == 8);
    j["Version"] = 7;
    Graph loaded = Graph::Parse(j);
    CHECK(loaded.SourceVersion == 7 && loaded.Variables.at("Joins").Replicated && loaded.Nodes.size() == 1 && loaded.Serialize()["Version"] == 8);
    // The scene change and lag compensation nodes in a format 7 file are refused; format 8 takes them.
    for (const char* kind : { "Net.ServerLoadScene", "Event.NetworkSceneLoaded" })
    {
        Graph g = FlowGraph();
        g.Nodes.erase(std::remove_if(g.Nodes.begin(), g.Nodes.end(), [&](const Node& n) { return IsVersion8Node(n.Kind) && n.Kind != kind; }), g.Nodes.end());
        g.Links.clear();
        auto old = g.Serialize();
        old["Version"] = 7;
        bool refused = false;
        try
        {
            Graph::Parse(old);
        }
        catch (const std::exception& e)
        {
            refused = std::string(e.what()).find("version 8") != std::string::npos;
        }
        CHECK(refused);
        CHECK(Graph::Parse(g.Serialize()).Nodes.size() == g.Nodes.size());
    }
    CHECK(FlowGraph().Validate().empty());
}

// ------------------------------------------------------------------ entity references
TEST(NetEntityReferencesMapThroughNetworkIdsWithSpawnOrderAndDespawn)
{
    Game g;
    g.Settings.SnapshotBudget = 1; // one entity a snapshot: the spawn order on the client is the server's network-id order
    g.Server.Net->Stop();
    g.Server.Manager->Stop();
    g.Server.Manager = std::make_unique<SceneManager>();
    CHECK(g.Server.Manager->Start(std::filesystem::path("Scenes/Arena.zscene")));
    g.Server.Net = std::make_unique<Session>();
    CHECK(g.Server.Net->StartServer(g.Server.Active(), g.Net->Open(Game::Port), g.Settings));
    g.Server.Net->Follow(*g.Server.Manager);
    auto& a = g.AddClient({}, 0, {}, true, "Scenes/Arena.zscene");
    CHECK(g.StepUntil([&] { return g.AllReady(); }));
    g.Step(30);
    // The referring entity is spawned first (a lower network id: it reaches the client a snapshot before its target).
    Entity holder = g.Server.Net->Spawn("Prefabs/Keeper.zprefab", { 0, 0, 0 });
    Entity target = g.Server.Net->Spawn("Prefabs/Pickup.zprefab", { 1, 0, 0 });
    CHECK(g.NetIdOf(holder) < g.NetIdOf(target));
    GetProbe(holder)->Target = EntityRef{ uint64_t(target.GetUUID()) };
    bool holderBeforeTarget = false, wrongWhilePending = false;
    CHECK(g.StepUntil([&] {
        Entity h = a.Net->FindEntity(g.NetIdOf(holder));
        Entity t = a.Net->FindEntity(g.NetIdOf(target));
        if (h && !t)
        {
            holderBeforeTarget = true;
            wrongWhilePending |= GetProbe(h) && GetProbe(h)->TargetNotes > 0; // nothing written while the target is not here
        }
        return h && t && GetProbe(h) && GetProbe(h)->Target.ID == uint64_t(t.GetUUID());
    }, 120));
    Entity mine = a.Net->FindEntity(g.NetIdOf(holder));
    Entity theirs = a.Net->FindEntity(g.NetIdOf(target));
    CHECK(holderBeforeTarget && !wrongWhilePending);
    // The same entity on both sides, under different UUIDs: the reference is this side's.
    CHECK(theirs.GetUUID() != target.GetUUID() && GetProbe(mine)->Resolve(GetProbe(mine)->Target) == theirs);
    CHECK(GetProbe(mine)->TargetNotes == 1 && GetProbe(mine)->TargetSeen.back() == uint64_t(theirs.GetUUID()));
    // RPC arguments: a client names its copy, the server gets its own; the server names one, every client its own -
    // even when the RPC comes before the snapshot that spawns it (it waits for it).
    g.Settings.SnapshotBudget = 900;
    CHECK(Net::Call(mine, "Aim", nlohmann::json::array({ uint64_t(theirs.GetUUID()) }), false));
    CHECK(Net::Call(mine, "Mark", nlohmann::json::array({ nlohmann::json::array({ uint64_t(theirs.GetUUID()), uint64_t(mine.GetUUID()) }) }), false));
    g.Step(20);
    CHECK(GetProbe(holder)->Aimed.ID == uint64_t(target.GetUUID()));
    CHECK(GetProbe(holder)->Group.size() == 2 && GetProbe(holder)->Group[0].ID == uint64_t(target.GetUUID()) && GetProbe(holder)->Group[1].ID == uint64_t(holder.GetUUID()));
    Entity fresh = g.Server.Net->Spawn("Prefabs/Pickup.zprefab", { 2, 0, 0 });
    CHECK(Net::Call(holder, "Spot", nlohmann::json::array({ uint64_t(fresh.GetUUID()) }), false));
    CHECK(GetProbe(holder)->Seen.ID == uint64_t(fresh.GetUUID())); // (the server runs it too)
    CHECK(g.StepUntil([&] { return a.Net->FindEntity(g.NetIdOf(fresh)) && GetProbe(mine)->Seen.ID != 0; }, 200));
    CHECK(GetProbe(mine)->Seen.ID == uint64_t(a.Net->FindEntity(g.NetIdOf(fresh)).GetUUID()));
    // A scene object keeps its UUID (the same on both sides): no mapping needed, none done.
    Entity board = g.Server.Manager->FindEntityByUUID(UUID(ArenaBoard));
    GetProbe(holder)->Target = EntityRef{ uint64_t(board.GetUUID()) };
    CHECK(g.StepUntil([&] { return GetProbe(mine)->Target.ID == uint64_t(ArenaBoard); }, 60));
    // Despawned: the reference goes null on the client too.
    GetProbe(holder)->Target = EntityRef{ uint64_t(target.GetUUID()) };
    CHECK(g.StepUntil([&] { return GetProbe(mine)->Target.ID == uint64_t(theirs.GetUUID()); }, 60));
    CHECK(g.Server.Net->Despawn(target));
    CHECK(g.StepUntil([&] { return GetProbe(mine)->Target.ID == 0; }, 120));
    CHECK(!a.Net->FindEntity(g.NetIdOf(holder)) == false && !GetProbe(mine)->Resolve(GetProbe(mine)->Target));
}
