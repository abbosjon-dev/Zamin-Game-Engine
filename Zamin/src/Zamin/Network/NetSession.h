#pragma once

/// @file
/// @brief The networked game on top of the transport (docs/Networking.md): one Session per Scene, the server
/// authoritative. The server runs the game at a fixed tick, gives every entity with a NetworkIdentityComponent a
/// network id and an owner, and sends each client a snapshot every tick: the transforms and replicated fields
/// (ZM_REPLICATED, graph variables marked Replicated) of the entities relevant to it (distance-based interest),
/// delta-compressed against the last snapshot that client acknowledged; entities that enter a client's view are
/// spawned there (their prefab, or the scene's own entity), the ones that leave it or are destroyed despawn.
/// Clients show the other entities interpolated between snapshots, and move the entities they own whose
/// NetworkTransform says Predict at once from their input (client-side prediction) and reconcile with the server's
/// state (replaying the inputs it has not processed yet). RPCs (C++: ZM_SERVER_RPC ..., graphs: Graph::Rpcs) go to
/// the server (from the entity's owner only, unless AnyClient), to the owner's client or to every client the
/// entity is relevant to; their arguments are checked against the declared types on receipt.
///
/// The scene drives it: Scene::UpdateRuntime calls BeforeUpdate (receive, apply snapshots, predict, server ticks
/// with the clients' inputs) and AfterUpdate (snapshots, inputs and acks out) of the session attached to it.
///
/// A session that follows a SceneManager (Follow) lives across scene changes: the server drives them (LoadScene, or
/// any Single / Additive load of its own game) - every client gets "load these scenes, generation N", loads them in
/// the background and answers "ready for N"; the server sends a client no snapshot of the new scenes before that
/// answer (and kicks it after SceneLoadTimeout). Late joiners get the server's scenes the same way. Networked
/// entities in the DontDestroyOnLoad scene survive the change on every side.

#include "Zamin/Network/NetHitbox.h"
#include "Zamin/Network/NetTransport.h"
#include "Zamin/Scene/SceneManager.h"
#include "Zamin/Scene/Entity.h"
#include "Zamin/Scripting/ScriptMethod.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace Zamin {
    class Scene;
    struct ScriptMessage;
    class ScriptableEntity;
    struct NetworkTransformComponent;
}

namespace Zamin::Net {

    /// The version of the session's own messages (snapshots, inputs, RPCs): part of the handshake check together
    /// with the game's ProtocolVersion. 2: scene generations (networked scene changes), entity references by
    /// network id, the client's view time for lag compensation, quantized transforms.
    constexpr uint16_t SessionProtocol = 2;

    enum class Role { None, Server, Client };

    struct SessionSettings
    {
        TransportSettings Transport;
        uint32_t TickRate = 30;           ///< server ticks (and snapshots) a second, 1..120
        float RelevanceRadius = 40.0f;    ///< an entity farther than this from a client's own entity is not sent to it
        size_t SnapshotBudget = 900;      ///< bytes of entity data in one snapshot (the rest follows in the next ones)
        bool Host = false;                ///< a server that is also a player: the host plays as client 0
        double MaxRpcsPerSecond = 60;     ///< per client, with one second of burst; more are dropped (counted)
        bool DespawnOwnedOnLeave = true;  ///< a client that left for good: the entities it owned are destroyed
        double ReconnectSeconds = 20.0;   ///< a client that lost its connection tries to resume this long
        /// The input vector (an InputVector of the project's input map) a predicted entity is moved with, unless
        /// the entity names its own (NetworkTransformComponent::MoveAction).
        std::string MoveAction = "Move";
        /// Every this many ticks, a "NETSTATE tick=..." line with the server's state of every entity (the server:
        /// what it sends; a client: what it decoded) - tests compare the lines of both sides (0: off).
        uint32_t StateLogEvery = 0;
        /// Server: a client that has not loaded the server's scenes this many seconds after it was told to is
        /// kicked (DisconnectReason::LoadTimeout).
        double SceneLoadTimeout = 30.0;
        /// Lag compensation (server): how much of the networked hitboxes' past it keeps (seconds), and how far back a
        /// client's view may rewind them - a client whose view is older (more latency) is compensated only this much,
        /// so a laggy shooter cannot hit where a target was long ago (the target's side of the trade-off). 0.3 s: a
        /// round trip of 150-180 ms plus the 100 ms interpolation delay and a tick is compensated in full.
        double RewindHistorySeconds = 1.0;
        double MaxRewindSeconds = 0.3;
        /// Snapshot quantization (server; the clients get it with the welcome): positions and scales in steps of
        /// PositionPrecision / ScalePrecision, rotations (Euler radians) in steps of RotationPrecision - every side
        /// then has exactly the same values (the error is at most half a step); a changed value goes as the change
        /// from the client's baseline in steps (a zig-zag varint: one byte for up to 63 steps). 0: as 32-bit floats.
        /// A predicted entity's position is kept on the grid on every side (prediction stays exact).
        float PositionPrecision = 0.001f;
        float RotationPrecision = 0.0005f;
        float ScalePrecision = 0.001f;
    };

    /// Quantization of one value (SessionSettings::PositionPrecision ...): its step count, and back. A step of 0: the
    /// value's float bits are not touched (Quantize is then unused).
    int64_t Quantize(float value, float step);
    float Dequantize(int64_t steps, float step);

    /// A raycast against the networked hitboxes as a client saw them (Session::RewoundRaycast).
    struct RewoundHit
    {
        bool Hit = false;
        Entity Target;                 ///< the entity hit (its hitbox: its collider)
        glm::vec3 Point{ 0.0f };       ///< where the ray entered it (rewound)
        float Distance = 0.0f;         ///< along the normalized direction
        double RewoundSeconds = 0;     ///< how far back the hitboxes were (0: now)
        bool Clamped = false;          ///< the client's view was older than MaxRewindSeconds: rewound only that far
    };

    /// A scene of the networked game: the server's set (GetScenes), the first one loaded Single, the others
    /// Additive in order. Generation: the scene change that loaded it (0: the scene the session started with).
    struct NetScene
    {
        std::string Path;     ///< relative to the assets ("": the server does not know its file)
        bool Additive = false;
        uint32_t Generation = 0;
        bool operator==(const NetScene&) const = default;
    };

    /// Client: the scene change it is loading (the Player's loading screen).
    struct SceneLoadState
    {
        bool Loading = false;     ///< told to load scenes it does not have yet
        uint32_t Generation = 0;  ///< the server's generation it is loading
        std::string Path;         ///< the scene loading now
        float Progress = 0.0f;    ///< 0..1 of that scene (AsyncOperation::GetProgress)
        double Seconds = 0;       ///< since it was told
    };

    /// One line of the session's own log (the Network panel, the dedicated server's console).
    struct SessionLogEntry
    {
        double Time = 0;
        std::string Text;
    };

    struct SessionStats
    {
        uint32_t Tick = 0;                ///< the server's tick (client: the latest snapshot's)
        size_t NetworkedEntities = 0;     ///< with a network id on this side
        size_t ReplicatedEntities = 0;    ///< server: entity states sent in the last tick's snapshots (all clients)
        uint64_t SnapshotsSent = 0, SnapshotsReceived = 0, SnapshotsDropped = 0, SnapshotBytes = 0;
        uint64_t RpcsSent = 0, RpcsReceived = 0, RpcsRejected = 0;
        uint64_t InputsReceived = 0, InputsRejected = 0, InputsMissed = 0, MalformedMessages = 0;
        uint64_t Corrections = 0;         ///< client: reconciliations that moved the predicted entity
        double LastCorrection = 0;        ///< client: how far the last one moved it
        double TickMs = 0, AverageTickMs = 0, MaxTickMs = 0; ///< server: the session's work in a tick
        double InterpolationDelay = 0;    ///< client: seconds the remote entities are shown behind the server
        uint32_t SceneGeneration = 0;     ///< the server's scene generation (client: the one it has loaded)
        uint64_t SceneChanges = 0;        ///< scene changes this side went through
        double LastSceneLoadMs = 0;       ///< the last change: server - its own load; client - told to ready
        uint64_t LoadTimeouts = 0;        ///< server: clients kicked for not loading in time
        uint64_t Rewinds = 0;             ///< server: rewound raycasts / scopes
        double LastRewindSeconds = 0;     ///< server: how far back the last one went
        double RewindUs = 0;              ///< server: the average cost of one (microseconds)
        size_t RewindFrames = 0;          ///< server: ticks of hitbox history kept
        size_t RemovalRecords = 0;        ///< bookkeeping of removed entities kept (client: ids the server destroyed and not
                                          ///< yet cleaned up here) - bounded by the entities present, not by the session's age
    };

    /// A client as the server sees it.
    struct SessionClient
    {
        uint32_t Id = 0;
        Address Peer;
        bool Connected = false;           ///< false: lost, may still resume
        ConnectionStats Stats;
        size_t Relevant = 0;              ///< entities in its last snapshot
        uint32_t AckedTick = 0;
        uint64_t RpcsRejected = 0, InputsRejected = 0;
        bool Ready = false;               ///< it has loaded the server's scenes (it gets snapshots)
        uint32_t ReadyGeneration = 0;     ///< the last generation it was ready for
        double LoadMs = 0;                ///< how long its last scene change took (told to ready, as the server saw it)
    };

    /// How this side's connection(s) are protected (the Network panel, reports).
    struct SessionSecurity
    {
        bool Encrypted = false;           ///< a session is running (every packet after the handshake is sealed)
        const char* Cipher = CipherSuite;
        Crypto::Key ServerKey{};          ///< server: its identity; client: the key the server showed (zero: none yet)
        bool Pinned = false;              ///< client: the settings pin the server key (else trust on first use)
        bool Password = false;            ///< server: it wants a password; client: it gives one
        uint64_t AuthFailed = 0, Replayed = 0, ResumeRefused = 0, BadDatagrams = 0; ///< refused packets / attempts
        uint64_t Denied[16]{};            ///< server: handshakes denied, by DisconnectReason
    };

    /// A replicated script field or graph variable of an entity: its name and value.
    using FieldValues = std::vector<nlohmann::json>;

    class Session
    {
    public:
        Session();
        ~Session();
        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;

        /// The session attached to the scene (nullptr: none - a game without networking).
        static Session* Of(const Scene& scene);

        /// Starts serving the scene (it must be running: OnRuntimeStart). The socket: UdpSocket::Open, a
        /// LoopbackNetwork's, optionally inside a LinkConditioner. Entities of the scene with a Network Identity
        /// become scene objects (both sides have them; matched by UUID).
        bool StartServer(Scene& scene, std::unique_ptr<Socket> socket, const SessionSettings& settings, std::string* error = nullptr);
        /// Connects the scene to a server (the same project and scene). resumeId / resumeSecret: a session of an
        /// earlier run to resume (GetResumeSecret), 0 / all zero for a new one.
        bool StartClient(Scene& scene, std::unique_ptr<Socket> socket, const Address& server, const SessionSettings& settings, uint32_t resumeId = 0,
                         const Crypto::Key& resumeSecret = {}, std::string* error = nullptr);
        /// Says goodbye (clients) or stops serving (every client gets Shutdown); the scene is detached.
        void Stop();
        /// Follows the scene manager the session's scene belongs to (call it after StartServer / StartClient; the
        /// manager must outlive the session or Stop it first): the session lives across its scene changes, every
        /// scene it runs (additive, DontDestroyOnLoad) is part of the networked game, a client loads the scenes the
        /// server has (in the background) and the server follows its own game's scene loads.
        void Follow(SceneManager& manager);
        SceneManager* GetSceneManager() const { return m_Manager; }

        Role GetRole() const { return m_Role; }
        bool IsServer() const { return m_Role == Role::Server; }
        bool IsClient() const { return m_Role == Role::Client; }
        bool IsHost() const { return m_Role == Role::Server && m_Settings.Host; }
        /// Client: connected (or resumed) to the server. Server: serving.
        bool IsConnected() const;
        /// The local player's client id: a client's own (0 before it is connected), the host's 0.
        uint32_t GetLocalClient() const { return m_LocalClient; }
        /// Client: trying to resume a lost connection.
        bool IsReconnecting() const { return m_Reconnecting; }
        /// Client: the secret that resumes this session (ClientTransport::GetResumeSecret; zero before connected).
        Crypto::Key GetResumeSecret() const;
        SessionSecurity GetSecurity() const;
        DisconnectReason GetLastDisconnectReason() const { return m_LastReason; }
        Scene* GetScene() const { return m_Scene; }
        const SessionSettings& GetSettings() const { return m_Settings; }
        Address GetLocalAddress() const;

        /// Scene::UpdateRuntime calls these (real time, not the game's time scale).
        void BeforeUpdate(float dt);
        void AfterUpdate(float dt);

        /// @name Entities
        /// @{
        /// Server: makes an entity of the prefab at `position`, owned by `owner` (0: the server), and replicates
        /// it. The prefab's root gets a Network Identity when it has none. An invalid entity on a client or for a
        /// prefab that cannot be read.
        Entity Spawn(const std::string& prefab, const glm::vec3& position, uint32_t owner = 0);
        /// Server: destroys a networked entity (at the end of the frame); it despawns on the clients.
        bool Despawn(Entity entity);
        /// The entity with this network id on this side (invalid: none).
        Entity FindEntity(uint32_t netId) const;
        /// The first entity the client owns (its player): interest is measured from it.
        Entity OwnedEntity(uint32_t client) const;
        /// Who owns the entity (0: the server). IsOwner: the entity is this side's own - a client's, or on the
        /// server (and the host) one the server owns (Owner 0). Authority is IsServer: the server decides for all.
        uint32_t OwnerOf(Entity entity) const;
        bool IsOwner(Entity entity) const;
        /// @}

        /// @name Scenes
        /// @{
        /// Server: loads a scene on every side (Single: instead of the loaded ones; Additive: next to them) - its own
        /// in the background, the clients' when they hear of it; false with a reason (a client, no SceneManager to
        /// follow, not a scene file). The game's own LoadScene on the server does the same. Without a session the
        /// game loads it itself (Net::LoadScene).
        bool LoadScene(const std::string& path, LoadSceneMode mode = LoadSceneMode::Single, std::string* error = nullptr);
        /// Server: unloads an additive scene on every side.
        bool UnloadScene(const std::string& path, std::string* error = nullptr);
        /// The server's scene generation (it grows with every scene change); a client: the generation it has loaded.
        uint32_t GetSceneGeneration() const;
        /// The networked game's scenes: the server's set (a client: the set it was last told).
        std::vector<NetScene> GetScenes() const;
        /// Client: the scene change it is loading (Loading false: none).
        SceneLoadState GetSceneLoad() const;
        /// Server: every scene of the current generation is in on this side.
        bool IsSceneReady() const;
        /// @}

        /// @name Lag compensation (server)
        /// The server keeps RewindHistorySeconds of the networked hitboxes (every entity with a Network Identity and a
        /// collider) and can rewind them to the time a client saw - its interpolation time, which every client sends
        /// with its input and with every server RPC it calls - so a hit check of that client's shot sees the targets
        /// where the shooter saw them. Clamped to MaxRewindSeconds; the client's own entities are not rewound.
        /// @{
        /// The server's time: the tick / the tick rate (seconds).
        double GetServerTime() const;
        /// The server time `client` saw: inside an RPC that client called, when it called it; else its latest input.
        /// Clamped to [now - MaxRewindSeconds, now]; `clamped` (optional): it was older. Now for an unknown client.
        double ViewTimeOf(uint32_t client, bool* clamped = nullptr) const;
        /// The networked hitboxes as `client` saw them (compensate false: as they are now); `ignore`: an entity left
        /// out (the shooter). Server, host or no session (then: now).
        RewoundHit RewoundRaycast(uint32_t client, const glm::vec3& origin, const glm::vec3& direction, float maxDistance, Entity ignore = {}, bool compensate = true);
        /// Every networked entity with a hitbox and where `client` saw it (its own: where it is now).
        std::vector<std::pair<Entity, Pose>> RewoundPoses(uint32_t client, double* seconds = nullptr);
        /// While it lives, the networked entities with hitboxes stand where `client` saw them (their transforms; the
        /// physics bodies stay): game code measures against them; restored when it ends.
        class RewindScope
        {
        public:
            RewindScope(Session& session, uint32_t client);
            ~RewindScope();
            RewindScope(const RewindScope&) = delete;
            RewindScope& operator=(const RewindScope&) = delete;
            double GetSeconds() const { return m_Seconds; } ///< how far back
        private:
            std::vector<std::pair<Entity, Pose>> m_Saved;
            double m_Seconds = 0;
        };
        /// Debug drawing of every rewound (compensated) raycast (DebugDraw, 1.5 s): the ray, the target's hitbox (the one hit, else
        /// the one the ray passed closest to) where the shooter saw it (cyan; green: hit), where it is now (red), the hit.
        void SetShowLagCompensation(bool show) { m_ShowLagCompensation = show; }
        bool GetShowLagCompensation() const { return m_ShowLagCompensation; }
        /// @}

        /// @name RPCs
        /// @{
        /// Calls an RPC of the entity's script: a C++ method registered with ZM_SERVER_RPC / ZM_CLIENT_RPC /
        /// ZM_MULTICAST_RPC (graph false) or an RPC the entity's graph defines (graph true); args are its
        /// parameters in order. Server RPCs are called by a client (on the host and without a session they run
        /// at once), Client and Multicast RPCs by the server (Multicast runs on the server too). False with a
        /// reason when the RPC is unknown, of another kind, the arguments do not fit, or this side may not call it.
        bool Call(Entity entity, const std::string& name, const nlohmann::json& args, bool graph, std::string* error = nullptr);
        /// @}

        /// @name Monitoring
        /// @{
        SessionStats GetStats() const;
        std::vector<SessionClient> GetClients() const;
        const Connection* GetServerConnection() const;
        const std::deque<SessionLogEntry>& GetLog() const { return m_Log; }
        /// Every networked entity on this side: NetId, Owner, Name, Position and its replicated values by name.
        nlohmann::json DescribeEntities() const;
        /// The link conditioner the session's socket goes through (nullptr: it was not started in one).
        LinkConditioner* GetConditioner() const { return m_Conditioner; }
        /// @}

        /// Replaces where a predicted entity's input comes from (tests, bots): the move vector for this tick. Stop
        /// forgets it.
        void SetInputSource(std::function<glm::vec2(Entity)> source) { m_InputSource = std::move(source); }
        /// Lines the session logs also go here (the dedicated server prints them).
        void SetLogSink(std::function<void(const std::string&)> sink) { m_LogSink = std::move(sink); }
        /// Called when a scene of the session is destroyed: a followed one is let go (the session goes on); the
        /// session's only scene stops it.
        void OnSceneDestroyed(Scene& scene);
        /// Scene::UpdateRuntime of a scene of this session (once a frame: only the primary scene's runs it).
        bool IsPrimary(const Scene& scene);

        /// The movement a predicted NetworkTransform makes in one tick (both sides run exactly this).
        static glm::vec3 Move(const NetworkTransformComponent& transform, glm::vec3 position, glm::vec2 input, float dt);
        /// Whether a value fits a reflected parameter type (RPC arguments are checked with it on receipt).
        static bool Fits(const ScriptValueType& type, const nlohmann::json& value);

        struct EntityState;
        struct Impl;

    private:
        void Log(std::string text);
        bool Attach(Scene& scene, std::string* error);
        void Detach();
        void Link(Scene& scene);
        void Unlink(Scene& scene);
        void OnManagerEvent(const ScriptMessage& message);
        // Every scene of the networked game (the followed manager's, else the session's one).
        std::vector<Scene*> Scenes() const;
        Entity Lookup(UUID uuid) const;
        // Entity references across the wire (docs/Networking.md): out - a spawned networked entity's UUID becomes
        // {"$n": network id} (a UUID of nothing here: 0); in - back to this side's UUID (unresolved: not here (yet), 0).
        nlohmann::json RefOut(const nlohmann::json& value, uint8_t kind) const;
        nlohmann::json RefIn(const nlohmann::json& value, bool& unresolved) const;
        void AdoptSceneObjects(Scene& scene);
        void Announce();
        void ClientScenePump(double now);
        void ClientSceneChanged(double now);
        void ServerSceneChanged(double now);
        // Client: the server time it shows the others at (its interpolation time), in 1/256 ticks (0: not known yet).
        uint64_t ViewStamp() const;

        Role m_Role = Role::None;
        Scene* m_Scene = nullptr;
        SceneManager* m_Manager = nullptr;
        std::vector<uint64_t> m_ManagerSubscriptions;
        std::vector<Scene*> m_Linked;
        SessionSettings m_Settings;
        uint32_t m_LocalClient = 0;
        bool m_Reconnecting = false;
        DisconnectReason m_LastReason = DisconnectReason::None;
        LinkConditioner* m_Conditioner = nullptr;
        bool m_ShowLagCompensation = false;
        std::function<glm::vec2(Entity)> m_InputSource;
        std::function<void(const std::string&)> m_LogSink;
        std::deque<SessionLogEntry> m_Log;
        std::unique_ptr<Impl> m_Impl;
    };

    /// The scene's link to its session (in the registry's context; Session::Of reads it).
    struct SceneLink
    {
        Session* Owner = nullptr;
    };

    /// @name For scripts (Zamin/Network/Net.h has the C++ helpers)
    /// Without a session a game is its own server: IsServer true, IsClient false, every entity its own.
    /// @{
    bool IsServer(const Scene& scene);
    bool IsClient(const Scene& scene);
    bool IsOwner(Entity entity);
    /// Session::Call on the entity's scene's session; without one the RPC runs here at once (the game is its own
    /// server): every kind, after the same argument checks.
    bool Call(Entity entity, const std::string& name, const nlohmann::json& args, bool graph, std::string* error = nullptr);
    /// The client that called the RPC running now (0: the server / the host, or no RPC running).
    uint32_t RpcSender();
    /// @}

    /// Scene::UpdateRuntime / ~Scene call these.
    void SceneBeforeUpdate(Scene& scene, float dt);
    void SceneAfterUpdate(Scene& scene, float dt);
    void SceneDestroyed(Scene& scene);

}
