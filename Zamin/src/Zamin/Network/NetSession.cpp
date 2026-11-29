#include "Zamin/Network/NetSession.h"

#include "Zamin/Core/Input.h"
#include "Zamin/Core/Log.h"
#include "Zamin/Core/Profiler.h"
#include "Zamin/Debug/DebugDraw.h"
#include "Zamin/Network/NetCodec.h"
#include "Zamin/Project/Project.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scene/PrefabCache.h"
#include "Zamin/Scene/Scene.h"
#include "Zamin/Scene/SceneSerializer.h"
#include "Zamin/Scripting/EventBus.h"
#include "Zamin/Scripting/ScriptEngine.h"
#include "Zamin/Scripting/ScriptableEntity.h"
#include "Zamin/Scripting/Visual/VisualGraphHost.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <limits>
#include <cmath>
#include <format>

namespace Zamin::Net {

    using json = nlohmann::json;

    namespace {
        // Session messages (the first byte of a transport message).
        enum class Msg : uint8_t
        {
            Welcome = 1,   ///< server -> client, reliable: the client id, the tick rate, the inputs it had processed
            Snapshot = 2,  ///< server -> client, unreliable: entity states (delta against the acked snapshot)
            Rpc = 3,       ///< server -> client: a Client or Multicast RPC
            SceneSet = 4,  ///< server -> client, reliable: the scenes of generation N (load them, then SceneReady)
            SceneStart = 5, ///< server -> client, reliable: ready acknowledged - the scene objects destroyed meanwhile
            ClientTick = 10, ///< client -> server, unreliable: the newest snapshot it decoded and its recent inputs
            ServerRpc = 11,  ///< client -> server: a Server RPC
            SceneReady = 12, ///< client -> server, reliable: it has the scenes of generation N
        };
        constexpr size_t MaxScenes = 32;
        constexpr uint8_t RpcGraph = 1, RpcMulticast = 2;
        constexpr size_t HistorySize = 32;     // server: snapshots kept per client as delta baselines
        constexpr size_t ReceivedSize = 64;    // client: decoded snapshots kept as baselines
        constexpr size_t MaxInputsPerMessage = 16;
        constexpr size_t MaxPendingInputs = 128;
        constexpr size_t MaxFields = 64;
        constexpr uint32_t MaxMalformed = 32;
        constexpr double PendingRpcSeconds = 1.0;
        const ValueLimits FieldLimits{ 6, 1024, 256, 2048 };
        // Entity references on the wire: a spawned networked entity as {"$n": network id} (its UUID differs on every
        // side), anything else as its UUID (the scene's own entities: the same on both sides).
        constexpr uint8_t RefNone = 0, RefEntity = 1, RefArray = 2;
        constexpr double PendingRefSeconds = 1.0;
        bool IsNetRef(const json& v)
        {
            if (!v.is_object() || v.size() != 1 || !v.contains("$n")) return false;
            const json& id = v["$n"];
            return id.is_number_unsigned() || (id.is_number_integer() && id.get<int64_t>() > 0) ||
                   (id.is_number_float() && id.get<double>() >= 1 && id.get<double>() <= 4294967295.0 && std::floor(id.get<double>()) == id.get<double>());
        }
        uint64_t NetRefId(const json& v) { return v["$n"].is_number_float() ? uint64_t(v["$n"].get<double>()) : v["$n"].get<uint64_t>(); }
        bool HasNetRef(const json& v) { return IsNetRef(v) || (v.is_array() && std::any_of(v.begin(), v.end(), IsNetRef)); }

        // A move input on the wire: two signed 16-bit fractions of 1.
        std::pair<int16_t, int16_t> QuantizeInput(glm::vec2 v)
        {
            auto q = [](float f) { return int16_t(std::lround(std::clamp(f, -1.0f, 1.0f) * 32767.0f)); };
            return { q(v.x), q(v.y) };
        }
        glm::vec2 DequantizeInput(int16_t x, int16_t y) { return { float(x) / 32767.0f, float(y) / 32767.0f }; }

        double Seconds()
        {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        // ---------------------------------------------------------------- script fields as values
        bool Replicable(const ScriptFieldInfo& f) { return f.IsReplicated && f.Type != ScriptFieldType::Curve && f.Type != ScriptFieldType::None; }

        json ToJson(const ScriptFieldValue& v)
        {
            auto vec = [&](int n) {
                float f[4]{};
                std::memcpy(f, v.Data, sizeof(float) * size_t(n));
                json a = json::array();
                for (int i = 0; i < n; ++i) a.push_back(double(f[i]));
                return a;
            };
            switch (v.Type)
            {
                case ScriptFieldType::Float: return double(v.Get<float>());
                case ScriptFieldType::Int: return int64_t(v.Get<int>());
                case ScriptFieldType::Bool: return v.Get<bool>();
                case ScriptFieldType::Vec2: return vec(2);
                case ScriptFieldType::Vec3: return vec(3);
                case ScriptFieldType::Vec4: return vec(4);
                case ScriptFieldType::String: return v.StringValue;
                case ScriptFieldType::Entity: return v.Get<EntityRef>().ID;
                case ScriptFieldType::Enum: return v.GetEnum();
                default: return nullptr;
            }
        }

        bool FromJson(ScriptFieldType type, const json& j, ScriptFieldValue& out)
        {
            auto number = [&](double& d) {
                if (!j.is_number()) return false;
                d = j.get<double>();
                return std::isfinite(d) && std::abs(d) <= 3.0e38;
            };
            auto vec = [&](int n) {
                if (!j.is_array() || j.size() != size_t(n)) return false;
                float f[4]{};
                for (int i = 0; i < n; ++i)
                {
                    if (!j[size_t(i)].is_number()) return false;
                    const double d = j[size_t(i)].get<double>();
                    if (!std::isfinite(d) || std::abs(d) > 3.0e38) return false;
                    f[i] = float(d);
                }
                out.Type = type;
                std::memcpy(out.Data, f, sizeof(float) * size_t(n));
                return true;
            };
            double d = 0;
            switch (type)
            {
                case ScriptFieldType::Float:
                    if (!number(d)) return false;
                    out.Set(float(d));
                    return true;
                case ScriptFieldType::Int:
                    if (!j.is_number_integer() || j.get<int64_t>() < INT32_MIN || j.get<int64_t>() > INT32_MAX) return false;
                    out.Set(int(j.get<int64_t>()));
                    return true;
                case ScriptFieldType::Bool:
                    if (!j.is_boolean()) return false;
                    out.Set(j.get<bool>());
                    return true;
                case ScriptFieldType::Vec2: return vec(2);
                case ScriptFieldType::Vec3: return vec(3);
                case ScriptFieldType::Vec4: return vec(4);
                case ScriptFieldType::String:
                    if (!j.is_string() || j.get_ref<const std::string&>().size() > 1024) return false;
                    out.Set(j.get<std::string>());
                    return true;
                case ScriptFieldType::Entity:
                    if (!j.is_number_unsigned() && !(j.is_number_integer() && j.get<int64_t>() >= 0)) return false;
                    out.Set(EntityRef{ j.get<uint64_t>() });
                    return true;
                case ScriptFieldType::Enum:
                    if (!j.is_number_integer()) return false;
                    out.SetEnum(j.get<int64_t>());
                    return true;
                default: return false;
            }
        }

        VisualGraphHost* GraphHost(Entity e)
        {
            auto* nsc = e ? e.TryGetComponent<NativeScriptComponent>() : nullptr;
            return nsc && nsc->ClassName == "Zamin.VisualGraph" ? dynamic_cast<VisualGraphHost*>(nsc->Instance) : nullptr;
        }

        // The replicated members of the entity's script: names, and (when `values`) their values now; `refs`: which
        // hold entity references (RefEntity / RefArray: mapped through network ids on the wire).
        std::vector<std::string> FieldNamesOf(Entity e, FieldValues* values, std::vector<uint8_t>* refs = nullptr)
        {
            std::vector<std::string> names;
            auto* nsc = e.TryGetComponent<NativeScriptComponent>();
            if (!nsc) return names;
            if (nsc->ClassName == "Zamin.VisualGraph")
            {
                auto* host = GraphHost(e);
                if (!host) return names;
                const auto& variables = host->VM.Variables();
                for (const auto& [name, variable] : host->VM.Loaded().Variables)
                    if (variable.Replicated && names.size() < MaxFields)
                    {
                        names.push_back(name);
                        if (refs) refs->push_back(variable.Kind == Visual::Type::Entity ? RefEntity : variable.Kind == Visual::Type::ArrayEntity ? RefArray : RefNone);
                        if (values)
                        {
                            auto it = variables.find(name);
                            values->push_back(it == variables.end() ? json() : it->second);
                        }
                    }
                return names;
            }
            const auto* info = ScriptRegistry::Find(nsc->ClassName);
            if (!info) return names;
            for (const auto& field : info->Fields)
            {
                if (!Replicable(field) || names.size() >= MaxFields) continue;
                names.push_back(field.Name);
                if (refs) refs->push_back(field.Type == ScriptFieldType::Entity ? RefEntity : RefNone);
                if (!values) continue;
                ScriptFieldValue v;
                if (nsc->Instance) field.Load(nsc->Instance, v);
                else if (auto it = nsc->Fields.find(field.Name); it != nsc->Fields.end()) v = it->second;
                values->push_back(ToJson(v));
            }
            return names;
        }

        // Writes a replicated value into the entity's script (client); false when it cannot be written yet.
        bool WriteField(Entity e, const std::string& name, const json& value)
        {
            auto* nsc = e.TryGetComponent<NativeScriptComponent>();
            if (!nsc) return false;
            if (nsc->ClassName == "Zamin.VisualGraph")
            {
                auto* host = GraphHost(e);
                if (!host) return false;
                // (Event.Rep runs only for a value that differs from what the variable holds.)
                if (auto now = host->VM.Variables().find(name); now != host->VM.Variables().end() && now->second == value) return true;
                if (!host->VM.SetVariable(name, value)) return false;
                host->VM.Event("Rep." + name);
                return true;
            }
            const auto* info = ScriptRegistry::Find(nsc->ClassName);
            if (!info) return false;
            for (const auto& field : info->Fields)
            {
                if (field.Name != name || !Replicable(field)) continue;
                ScriptFieldValue v;
                if (!FromJson(field.Type, value, v)) return false;
                if (!nsc->Instance)
                {
                    nsc->Fields[field.Name] = v;
                    return true;
                }
                ScriptFieldValue current;
                field.Load(nsc->Instance, current);
                if (ToJson(current) == value) return true;
                if (!field.Store(nsc->Instance, v)) return false;
                if (field.RepNotify) field.RepNotify(nsc->Instance);
                return true;
            }
            return false;
        }

        bool ValidScenePath(const std::string& path)
        {
            if (path.empty() || path.size() > 256 || !path.ends_with(".zscene") || path.find("..") != std::string::npos || path.front() == '/' ||
                path.find('\\') != std::string::npos)
                return false;
            return std::none_of(path.begin(), path.end(), [](char c) { return c == 0; });
        }

        bool ValidPrefabPath(const std::string& path)
        {
            if (path.empty() || path.size() > 256 || !path.ends_with(".zprefab") || path.find("..") != std::string::npos || path.front() == '/' ||
                path.find('\\') != std::string::npos)
                return false;
            return std::none_of(path.begin(), path.end(), [](char c) { return c == 0; });
        }

        // An RPC resolved on the entity's script.
        struct RpcTarget
        {
            ScriptRpc Kind = ScriptRpc::None;
            bool Reliable = true, AnyClient = false;
            const ScriptMethodInfo* Method = nullptr;     // C++
            const Visual::RpcDefinition* Graph = nullptr; // graph
            VisualGraphHost* Host = nullptr;
            ScriptableEntity* Instance = nullptr;
        };

        bool Resolve(Entity e, const std::string& name, bool graph, RpcTarget& out, std::string& error)
        {
            auto* nsc = e ? e.TryGetComponent<NativeScriptComponent>() : nullptr;
            if (!nsc)
            {
                error = "the entity has no script";
                return false;
            }
            if (graph)
            {
                auto* host = GraphHost(e);
                if (!host)
                {
                    error = "the entity has no running graph";
                    return false;
                }
                auto it = host->VM.Loaded().Rpcs.find(name);
                if (it == host->VM.Loaded().Rpcs.end())
                {
                    error = "the graph defines no RPC " + name;
                    return false;
                }
                out.Graph = &it->second;
                out.Host = host;
                out.Kind = it->second.Kind == Visual::RpcDefinition::Target::Server ? ScriptRpc::Server
                           : it->second.Kind == Visual::RpcDefinition::Target::Client ? ScriptRpc::Client
                                                                                     : ScriptRpc::Multicast;
                out.Reliable = it->second.Reliable;
                out.AnyClient = it->second.AnyClient;
                return true;
            }
            const auto* info = ScriptRegistry::Find(nsc->ClassName);
            const auto* method = info ? info->FindMethod(name) : nullptr;
            if (!method || method->Rpc == ScriptRpc::None)
            {
                error = "no RPC " + nsc->ClassName + "." + name + " (ZM_SERVER_RPC / ZM_CLIENT_RPC / ZM_MULTICAST_RPC)";
                return false;
            }
            out.Method = method;
            out.Instance = nsc->Instance;
            out.Kind = method->Rpc;
            out.Reliable = method->RpcReliable;
            out.AnyClient = method->RpcAnyClient;
            return true;
        }

        bool CheckArgs(const RpcTarget& t, const json& args, std::string& error)
        {
            if (!args.is_array())
            {
                error = "the arguments are not a list";
                return false;
            }
            if (t.Graph)
            {
                if (args.size() != t.Graph->Params.size())
                {
                    error = std::format("expected {} arguments, got {}", t.Graph->Params.size(), args.size());
                    return false;
                }
                for (size_t i = 0; i < args.size(); ++i)
                    if (!t.Host->VM.Loaded().Fits(t.Graph->Params[i], args[i]))
                    {
                        error = "argument " + t.Graph->Params[i].Name + " is not a " + Visual::TypeName(t.Graph->Params[i].Kind);
                        return false;
                    }
                return true;
            }
            if (args.size() != t.Method->Parameters.size())
            {
                error = std::format("expected {} arguments, got {}", t.Method->Parameters.size(), args.size());
                return false;
            }
            for (size_t i = 0; i < args.size(); ++i)
                if (!Session::Fits(t.Method->Parameters[i].Type, args[i]))
                {
                    error = "argument " + t.Method->Parameters[i].Name + " is not a " + ScriptValueTypeName(t.Method->Parameters[i].Type);
                    return false;
                }
            return true;
        }

        // Which RPC parameters are entity references (scalar / array).
        std::vector<uint8_t> RefKinds(const RpcTarget& t)
        {
            std::vector<uint8_t> kinds;
            if (t.Graph)
                for (const auto& p : t.Graph->Params) kinds.push_back(p.Kind == Visual::Type::Entity ? RefEntity : p.Kind == Visual::Type::ArrayEntity ? RefArray : RefNone);
            else if (t.Method)
                for (const auto& p : t.Method->Parameters)
                    kinds.push_back(p.Type.Kind != ScriptValueKind::Entity ? RefNone : p.Type.Array ? RefArray : RefEntity);
            return kinds;
        }

        uint32_t s_RpcSender = 0;
        double s_RpcViewTime = -1.0; // the server RPC running now: when its client saw the world (-1: unknown)
        constexpr double ViewStampsPerTick = 256.0;

        bool Run(const RpcTarget& t, const std::string& name, const json& args, uint32_t sender, std::string& error)
        {
            const uint32_t previous = s_RpcSender;
            s_RpcSender = sender;
            bool ok = true;
            if (t.Graph)
            {
                json payload = json::object();
                payload["Sender"] = sender;
                for (size_t i = 0; i < args.size(); ++i) payload[t.Graph->Params[i].Name] = args[i];
                t.Host->VM.Event("Rpc." + name, std::move(payload));
                if (!t.Host->VM.Error().empty())
                {
                    error = t.Host->VM.Error();
                    ok = false;
                }
            }
            else if (!t.Instance)
            {
                error = "the script has no live instance";
                ok = false;
            }
            else
            {
                try
                {
                    t.Method->Invoke(t.Instance, args.empty() ? nullptr : &args[0]);
                }
                catch (const std::exception& e)
                {
                    error = e.what();
                    ok = false;
                }
            }
            s_RpcSender = previous;
            return ok;
        }

        void Broadcast(const std::vector<Scene*>& scenes, const char* name, uint32_t client)
        {
            ScriptMessage message;
            message.Name = name;
            message.Payload = client;
            for (Scene* scene : scenes)
                if (scene && scene->IsRunning()) scene->Broadcast(message);
        }
    }

    uint32_t RpcSender() { return s_RpcSender; }

    namespace {
        // Steps per unit: a step whose reciprocal is (nearly) a whole number counts in exact decimals (0.001f: 1000 a
        // metre, so 500 m is 500000 steps and back exactly 500).
        double StepsPerUnit(float step)
        {
            const double inverse = 1.0 / double(step);
            const double whole = std::round(inverse);
            return std::abs(inverse - whole) <= 1e-4 * inverse ? whole : inverse;
        }
    }
    int64_t Quantize(float value, float step) { return std::llround(std::clamp(double(value) * StepsPerUnit(step), -1.0e15, 1.0e15)); }
    float Dequantize(int64_t steps, float step) { return float(double(steps) / StepsPerUnit(step)); }

    namespace {
        glm::i64vec3 QuantizeVec(const glm::vec3& v, float step)
        {
            return step > 0 ? glm::i64vec3(Quantize(v.x, step), Quantize(v.y, step), Quantize(v.z, step)) : glm::i64vec3(0);
        }
        glm::vec3 DequantizeVec(const glm::i64vec3& q, float step) { return { Dequantize(q.x, step), Dequantize(q.y, step), Dequantize(q.z, step) }; }
        // A position on the precision's grid (0: unchanged).
        glm::vec3 Snap(const glm::vec3& v, float step) { return step > 0 ? DequantizeVec(QuantizeVec(v, step), step) : v; }
    }

    namespace {
        // "NETSTATE tick=T id:owner:x,y,z:{fields}" (StateLogEvery): the same text on both sides for the same state.
        template<typename World>
        std::string StateLine(uint32_t tick, const World& world)
        {
            std::string line = std::format("NETSTATE tick={}", tick);
            for (const auto& [netId, st] : world)
            {
                json fields = json::object();
                for (size_t i = 0; st->Names && i < st->Names->size() && i < st->Fields.size(); ++i) fields[(*st->Names)[i]] = st->Fields[i];
                line += std::format(" {}:{}:{:.3f},{:.3f},{:.3f}:{}", netId, st->Owner, st->Position.x, st->Position.y, st->Position.z, fields.dump());
            }
            return line;
        }
    }

    // ===================================================================== state
    struct Session::EntityState
    {
        uint32_t NetId = 0, Owner = 0;
        uint64_t SceneId = 0;  ///< a scene object's UUID (0: spawned from Prefab)
        std::string Prefab;
        std::shared_ptr<const std::vector<std::string>> Names;
        glm::vec3 Position{ 0.0f }, Rotation{ 0.0f }, Scale{ 1.0f };
        FieldValues Fields;
        bool Persistent = false; ///< in the DontDestroyOnLoad scene (it survives scene changes on every side)
        glm::i64vec3 QPosition{ 0 }, QRotation{ 0 }, QScale{ 0 }; ///< quantized (the steps of the session's precisions)
        bool operator==(const EntityState& o) const
        {
            return NetId == o.NetId && Owner == o.Owner && SceneId == o.SceneId && Prefab == o.Prefab && (Names == o.Names || (Names && o.Names && *Names == *o.Names)) &&
                   Position == o.Position && Rotation == o.Rotation && Scale == o.Scale && Fields == o.Fields && Persistent == o.Persistent;
        }
    };
    using StatePtr = std::shared_ptr<const Session::EntityState>;
    using WorldState = std::map<uint32_t, StatePtr>;

    struct Session::Impl
    {
        std::unique_ptr<ServerTransport> Server;
        std::unique_ptr<ClientTransport> Client;
        uint32_t Tick = 0;
        double Accumulator = 0;
        std::map<uint32_t, UUID> Entities; // network id -> the entity here
        SessionStats Stats;

        // Server.
        struct Remote
        {
            uint32_t Id = 0;
            bool Connected = true;
            bool HasAck = false;
            uint32_t AckedTick = 0;
            std::deque<std::pair<uint32_t, WorldState>> History;
            std::map<uint32_t, glm::vec2> Inputs;
            uint32_t LastInput = 0;
            double RpcTokens = 0, RpcRefill = 0;
            uint64_t RpcsRejected = 0, InputsRejected = 0;
            uint32_t Malformed = 0;
            size_t Rotate = 0, Relevant = 0;
            // Scenes: ready for the server's generation (it gets snapshots); told when; announced to the game.
            bool Ready = false, Announced = false;
            uint32_t ReadyGen = 0, EventGen = 0;
            double ToldAt = 0, Deadline = 0, LoadMs = 0;
            double ViewTime = -1; // lag compensation: the server time it saw with its latest input (-1: none yet)
        };
        std::map<uint32_t, Remote> Clients;
        WorldState Current;
        uint32_t NextNetId = 1;
        bool Ticked = false;
        std::set<uint64_t> DestroyedSceneObjects;
        std::set<UUID> Unreplicable; // warned about once
        double TickWork = 0;
        uint64_t TickCount = 0;
        // Server scenes: the networked game's scene set, its generation, this side's own loads of it.
        uint32_t Generation = 0;
        std::vector<NetScene> SceneSet;
        struct ServerLoad
        {
            Ref<AsyncOperation> Op;
            NetScene Scene;
        };
        std::vector<ServerLoad> Loads;
        bool ServerReady = true, SceneChanged = false, SingleChange = false;
        double ServerToldAt = 0;
        uint32_t HostEventGen = 0;
        // Lag compensation: the networked hitboxes' poses, a frame a tick (the oldest first).
        struct RewindFrame
        {
            double Time = 0;
            std::vector<std::pair<uint32_t, Pose>> Poses; // by network id
            const Pose* Find(uint32_t netId) const
            {
                auto it = std::lower_bound(Poses.begin(), Poses.end(), netId, [](const auto& p, uint32_t id) { return p.first < id; });
                return it != Poses.end() && it->first == netId ? &it->second : nullptr;
            }
        };
        std::deque<RewindFrame> Rewind;
        double RewindWork = 0;

        // Client.
        std::deque<std::pair<uint32_t, WorldState>> Received;
        uint32_t AppliedTick = 0, NewestTick = 0;
        bool HaveApplied = false;
        double ServerOffset = 0;
        bool HaveOffset = false;
        uint32_t TickRate = 30;
        // Quantization steps (the server's settings; a client takes them from the welcome); 0: floats.
        glm::vec3 Precision{ 0.0f };
        struct Sample
        {
            double Time;
            glm::vec3 Position, Rotation, Scale;
        };
        struct Local
        {
            UUID Uuid = 0;
            std::deque<Sample> Samples;
            FieldValues Applied;
            std::vector<bool> Written;
            std::vector<double> PendingSince; // an entity reference not here yet: since when
            bool SceneObject = false, Hidden = false; // a scene object out of this client's interest is hidden, not destroyed
        };
        std::set<uint32_t> Gone; // removed because the server destroyed them (not just out of interest)
        std::map<uint32_t, Local> Locals;
        struct Input
        {
            uint32_t Seq;
            glm::vec2 Move;
        };
        std::deque<Input> Pending;
        uint32_t InputSeq = 0;
        bool SendTick = false;
        struct QueuedRpc
        {
            uint32_t NetId;
            uint8_t Flags;
            std::string Name;
            json Args;
            double Until;
        };
        std::deque<QueuedRpc> QueuedRpcs;
        double ReconnectUntil = 0;
        bool Welcomed = false;
        // Client scenes: what the server wants (generation, set) and what this side has; the load on its way.
        bool Told = false, ReadySent = false, LoadFailed = false, NoManagerWarned = false;
        uint32_t WantGen = 0, HaveGen = 0;
        std::vector<NetScene> Want, Have;
        Ref<AsyncOperation> Loading;
        NetScene LoadingScene;
        double TellTime = 0;
    };

    // ===================================================================== helpers
    Session::Session() : m_Impl(std::make_unique<Impl>()) {}
    Session::~Session() { Stop(); }

    Session* Session::Of(const Scene& scene)
    {
        auto& registry = const_cast<Scene&>(scene).GetRegistry();
        auto* link = registry.ctx().find<SceneLink>();
        return link ? link->Owner : nullptr;
    }

    bool IsServer(const Scene& scene)
    {
        auto* s = Session::Of(scene);
        return !s || s->IsServer();
    }
    bool IsClient(const Scene& scene)
    {
        auto* s = Session::Of(scene);
        return s && s->IsClient();
    }
    bool IsOwner(Entity entity)
    {
        auto* s = entity ? Session::Of(*entity.GetScene()) : nullptr;
        return !s || s->IsOwner(entity);
    }

    bool Call(Entity entity, const std::string& name, const json& args, bool graph, std::string* error)
    {
        if (auto* s = entity ? Session::Of(*entity.GetScene()) : nullptr) return s->Call(entity, name, args, graph, error);
        RpcTarget t;
        std::string why;
        if (Resolve(entity, name, graph, t, why) && CheckArgs(t, args, why) && Run(t, name, args, 0, why)) return true;
        if (error) *error = why;
        return false;
    }

    void SceneBeforeUpdate(Scene& scene, float dt)
    {
        if (auto* s = Session::Of(scene); s && s->IsPrimary(scene)) s->BeforeUpdate(dt);
    }
    void SceneAfterUpdate(Scene& scene, float dt)
    {
        if (auto* s = Session::Of(scene); s && s->GetScene() == &scene) s->AfterUpdate(dt);
    }
    void SceneDestroyed(Scene& scene)
    {
        if (auto* s = Session::Of(scene)) s->OnSceneDestroyed(scene);
    }

    void Session::Log(std::string text)
    {
        ZM_CORE_INFO("[Network] {}", text);
        if (m_LogSink) m_LogSink(text);
        m_Log.push_back({ Now(), std::move(text) });
        while (m_Log.size() > 200) m_Log.pop_front();
    }

    bool Session::Attach(Scene& scene, std::string* error)
    {
        if (Session::Of(scene) && Session::Of(scene) != this)
        {
            if (error) *error = "the scene already has a network session";
            return false;
        }
        if (!scene.IsRunning())
        {
            if (error) *error = "the scene is not running (OnRuntimeStart)";
            return false;
        }
        m_Scene = &scene;
        Link(scene);
        return true;
    }

    void Session::Link(Scene& scene)
    {
        scene.GetRegistry().ctx().insert_or_assign(SceneLink{ this });
        if (std::find(m_Linked.begin(), m_Linked.end(), &scene) == m_Linked.end()) m_Linked.push_back(&scene);
    }

    void Session::Unlink(Scene& scene)
    {
        auto& ctx = scene.GetRegistry().ctx();
        if (auto* link = ctx.find<SceneLink>(); link && link->Owner == this) ctx.erase<SceneLink>();
        std::erase(m_Linked, &scene);
        if (m_Scene == &scene) m_Scene = nullptr;
    }

    void Session::Detach()
    {
        for (Scene* scene : std::vector<Scene*>(m_Linked)) Unlink(*scene);
        m_Linked.clear();
        if (m_Manager)
        {
            for (uint64_t id : m_ManagerSubscriptions) m_Manager->GetEventBus().Unsubscribe(id);
            m_Manager->SetSceneStartHook({});
        }
        m_ManagerSubscriptions.clear();
        m_Manager = nullptr;
        m_Scene = nullptr;
    }

    void Session::OnSceneDestroyed(Scene& scene)
    {
        if (m_Manager)
        {
            Unlink(scene); // a scene of the followed game went: the session goes on with the others
            return;
        }
        m_Scene = nullptr;
        std::erase(m_Linked, &scene);
        Stop();
    }

    bool Session::IsPrimary(const Scene& scene)
    {
        if (m_Manager)
        {
            Scene* active = m_Manager->GetActiveScene().get();
            if (active && active != m_Scene) Link(*active);
            m_Scene = active;
        }
        return m_Scene == &scene;
    }

    std::vector<Scene*> Session::Scenes() const
    {
        std::vector<Scene*> out;
        if (m_Manager)
        {
            for (const Ref<Scene>& scene : m_Manager->GetAllScenes()) out.push_back(scene.get());
            if (m_Scene && std::find(out.begin(), out.end(), m_Scene) == out.end()) out.insert(out.begin(), m_Scene);
        }
        else if (m_Scene) out.push_back(m_Scene);
        return out;
    }

    Entity Session::Lookup(UUID uuid) const
    {
        if (!uuid) return {};
        if (m_Manager)
        {
            if (Entity e = m_Manager->FindEntityByUUID(uuid)) return e;
        }
        return m_Scene ? m_Scene->GetEntityByUUID(uuid) : Entity();
    }

    json Session::RefOut(const json& v, uint8_t kind) const
    {
        auto one = [&](const json& x) -> json {
            if (!x.is_number_unsigned() && !(x.is_number_integer() && x.get<int64_t>() > 0)) return x;
            const uint64_t uuid = x.get<uint64_t>();
            if (!uuid) return x;
            Entity e = Lookup(UUID(uuid));
            if (!e) return uint64_t(0); // gone here: null there
            const auto* id = e.TryGetComponent<NetworkIdentityComponent>();
            if (id && id->NetId && !id->SceneObject) return json{ { "$n", id->NetId } };
            return x;
        };
        if (kind == RefEntity) return one(v);
        if (kind == RefArray && v.is_array())
        {
            json out = json::array();
            for (const json& x : v) out.push_back(one(x));
            return out;
        }
        return v;
    }

    json Session::RefIn(const json& v, bool& unresolved) const
    {
        auto one = [&](const json& x) -> json {
            if (!IsNetRef(x)) return x;
            const uint64_t netId = NetRefId(x);
            Entity e = netId && netId <= UINT32_MAX ? FindEntity(uint32_t(netId)) : Entity();
            if (!e)
            {
                unresolved = true;
                return uint64_t(0);
            }
            return uint64_t(e.GetUUID());
        };
        if (v.is_array())
        {
            json out = json::array();
            for (const json& x : v) out.push_back(one(x));
            return out;
        }
        return one(v);
    }

    void Session::AdoptSceneObjects(Scene& scene)
    {
        // The entities a scene came with that have a Network Identity: both sides have them (matched by UUID); the
        // server numbers them in UUID order.
        auto& registry = scene.GetRegistry();
        std::vector<std::pair<UUID, entt::entity>> found;
        for (auto e : registry.view<NetworkIdentityComponent>())
            if (!registry.get<NetworkIdentityComponent>(e).NetId) found.push_back({ registry.get<IDComponent>(e).ID, e });
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return uint64_t(a.first) < uint64_t(b.first); });
        for (auto& [uuid, e] : found)
        {
            auto& id = registry.get<NetworkIdentityComponent>(e);
            id.SceneObject = true;
            id.Owner = 0;
            if (m_Role != Role::Server) continue; // (a client: the server's state names it)
            id.NetId = m_Impl->NextNetId++;
            m_Impl->Entities[id.NetId] = uuid;
        }
    }

    void Session::Follow(SceneManager& manager)
    {
        if (m_Role == Role::None || m_Manager == &manager) return;
        m_Manager = &manager;
        // Every scene the manager starts from now on is part of the networked game before its scripts start.
        manager.SetSceneStartHook([this](Scene& scene) {
            Link(scene);
            AdoptSceneObjects(scene);
        });
        for (const Ref<Scene>& scene : manager.GetAllScenes())
            if (scene.get() != m_Scene)
            {
                Link(*scene);
                AdoptSceneObjects(*scene);
            }
        auto& bus = manager.GetEventBus();
        for (const char* name : { "SceneLoaded", "SceneUnloaded", "ActiveSceneChanged" })
            m_ManagerSubscriptions.push_back(bus.Subscribe(name, [this](const ScriptMessage& m) { OnManagerEvent(m); }));
        // The scene set both sides start with: the manager's file of the session's scene.
        const std::string path = m_Scene ? manager.GetScenePath(m_Scene) : std::string();
        if (m_Role == Role::Server) m_Impl->SceneSet = { NetScene{ path, false, m_Impl->Generation } };
        else if (m_Impl->Have.empty() || m_Impl->HaveGen == 0) m_Impl->Have = { NetScene{ path, false, 0 } };
        Log(std::format("Following the game's scenes ({})", path.empty() ? "the start scene has no file" : path));
    }

    void Session::OnManagerEvent(const ScriptMessage& m)
    {
        if (!m_Manager) return;
        Impl& s = *m_Impl;
        if (m.Name == "ActiveSceneChanged")
        {
            if (const auto* change = m.TryGet<ActiveSceneChange>(); change && change->Current.SceneRef) m_Scene = change->Current.SceneRef;
            return;
        }
        const auto* info = m.TryGet<SceneEventInfo>();
        if (!info || !info->SceneRef) return;
        Scene* scene = info->SceneRef;
        if (m.Name == "SceneUnloaded")
        {
            Unlink(*scene);
            // The server's game closed an additive scene of the set by itself: every client closes it too.
            if (m_Role == Role::Server && !info->Path.empty())
                for (size_t i = 1; i < s.SceneSet.size(); ++i)
                    if (s.SceneSet[i].Path == info->Path)
                    {
                        s.SceneSet.erase(s.SceneSet.begin() + std::ptrdiff_t(i));
                        ++s.Generation;
                        Announce();
                        break;
                    }
            return;
        }
        // SceneLoaded. Sub-scenes come with the scene that has them (on every side), the persistent scene is local.
        Link(*scene);
        if (m_Manager->IsSubScene(scene) || m_Manager->IsDontDestroyOnLoadScene(scene)) return;
        if (m_Role == Role::Server)
        {
            const bool additive = info->Mode == LoadSceneMode::Additive;
            if (std::any_of(s.Loads.begin(), s.Loads.end(), [&](const Impl::ServerLoad& l) { return l.Scene.Path == info->Path && l.Scene.Additive == additive; }))
                return; // one of the session's own: BeforeUpdate sees it done
            // The server's game loaded a scene by itself (LoadScene, a script): every client follows.
            if (info->Path.empty())
            {
                Log(std::format("The server loaded a scene without a file ('{}'): the clients cannot follow it", scene->GetName()));
                return;
            }
            ++s.Generation;
            if (additive) s.SceneSet.push_back({ info->Path, true, s.Generation });
            else s.SceneSet = { NetScene{ info->Path, false, s.Generation } };
            s.SingleChange |= !additive;
            s.ServerToldAt = Now();
            s.SceneChanged = true;
            Announce();
            return;
        }
        if (!s.Loading || s.Loading->GetScene().get() != scene)
            Log(std::format("This client loaded '{}' by itself: the server's networked entities are not in it", info->Path.empty() ? scene->GetName() : info->Path));
    }

    Crypto::Key Session::GetResumeSecret() const { return m_Impl->Client ? m_Impl->Client->GetResumeSecret() : Crypto::Key{}; }

    SessionSecurity Session::GetSecurity() const
    {
        SessionSecurity s;
        if (m_Impl->Server)
        {
            const ServerCounters& c = m_Impl->Server->GetCounters();
            s.Encrypted = m_Impl->Server->IsRunning();
            s.ServerKey = m_Impl->Server->GetPublicKey();
            s.Password = m_Impl->Server->RequiresPassword();
            s.AuthFailed = c.AuthFailed;
            s.Replayed = c.Replayed;
            s.ResumeRefused = c.ResumeRefused;
            s.BadDatagrams = c.BadDatagrams;
            std::copy(std::begin(c.Denied), std::end(c.Denied), std::begin(s.Denied));
        }
        else if (m_Impl->Client)
        {
            s.Encrypted = m_Impl->Client->IsConnected();
            s.ServerKey = m_Impl->Client->GetServerKey();
            s.Pinned = m_Impl->Client->IsServerKeyPinned();
            s.Password = !m_Settings.Transport.Password.empty();
            s.AuthFailed = m_Impl->Client->GetCounters().AuthFailed;
            s.Replayed = m_Impl->Client->GetCounters().Replayed;
        }
        return s;
    }

    Address Session::GetLocalAddress() const
    {
        if (m_Impl->Server) return m_Impl->Server->GetLocalAddress();
        if (m_Impl->Client && m_Impl->Client->GetSocket()) return m_Impl->Client->GetSocket()->GetLocalAddress();
        return {};
    }

    bool Session::IsConnected() const
    {
        if (m_Role == Role::Server) return m_Impl->Server && m_Impl->Server->IsRunning();
        return m_Role == Role::Client && m_Impl->Client && m_Impl->Client->IsConnected();
    }

    glm::vec3 Session::Move(const NetworkTransformComponent& t, glm::vec3 p, glm::vec2 input, float dt)
    {
        if (!std::isfinite(input.x) || !std::isfinite(input.y)) input = glm::vec2(0.0f);
        if (glm::length(input) > 1.0f) input = glm::normalize(input);
        const glm::vec2 step = input * t.MoveSpeed * dt;
        glm::vec2 plane = t.Plane == NetworkTransformComponent::MovePlane::XZ ? glm::vec2(p.x, p.z) : glm::vec2(p.x, p.y);
        plane += t.Plane == NetworkTransformComponent::MovePlane::XZ ? glm::vec2(step.x, -step.y) : step;
        if (t.ClampToBounds) plane = glm::clamp(plane, glm::min(t.BoundsMin, t.BoundsMax), glm::max(t.BoundsMin, t.BoundsMax));
        if (t.Plane == NetworkTransformComponent::MovePlane::XZ)
        {
            p.x = plane.x;
            p.z = plane.y;
        }
        else
        {
            p.x = plane.x;
            p.y = plane.y;
        }
        return p;
    }

    bool Session::Fits(const ScriptValueType& type, const json& v)
    {
        if (type.Array)
        {
            if (!v.is_array() || v.size() > 1024) return false;
            ScriptValueType element = type;
            element.Array = false;
            return std::all_of(v.begin(), v.end(), [&](const json& item) { return Fits(element, item); });
        }
        auto finite = [](const json& n) { return n.is_number() && std::isfinite(n.get<double>()) && std::abs(n.get<double>()) <= 3.0e38; };
        auto vector = [&](size_t n) { return v.is_array() && v.size() == n && std::all_of(v.begin(), v.end(), finite); };
        switch (type.Kind)
        {
            case ScriptValueKind::Void: return v.is_null();
            case ScriptValueKind::Bool: return v.is_boolean();
            case ScriptValueKind::Number:
                if (!finite(v)) return false;
                return !type.Integer || (std::floor(v.get<double>()) == v.get<double>() && std::abs(v.get<double>()) <= 9007199254740992.0);
            case ScriptValueKind::String: return v.is_string() && v.get_ref<const std::string&>().size() <= 65536;
            case ScriptValueKind::Vec2: return vector(2);
            case ScriptValueKind::Vec3: return vector(3);
            case ScriptValueKind::Vec4: return vector(4);
            case ScriptValueKind::Entity: return v.is_number_unsigned() || (v.is_number_integer() && v.get<int64_t>() >= 0);
            case ScriptValueKind::Enum:
            {
                if (!v.is_number_integer()) return false;
                const auto* info = ScriptRegistry::FindEnum(type.Named);
                return !info || std::any_of(info->Options.begin(), info->Options.end(), [&](const ScriptEnumOption& o) { return o.Value == v.get<int64_t>(); });
            }
            case ScriptValueKind::Struct:
            {
                const auto* info = ScriptRegistry::FindStruct(type.Named);
                if (!info || !v.is_object() || v.size() != info->Fields.size()) return false;
                for (const auto& field : info->Fields)
                {
                    auto it = v.find(field.Name);
                    if (it == v.end() || !Fits(field.Type, *it)) return false;
                }
                return true;
            }
        }
        return false;
    }

    // ===================================================================== start / stop
    bool Session::StartServer(Scene& scene, std::unique_ptr<Socket> socket, const SessionSettings& settings, std::string* error)
    {
        Stop();
        if (!socket)
        {
            if (error) *error = "no socket";
            return false;
        }
        m_Settings = settings;
        m_Settings.TickRate = std::clamp(m_Settings.TickRate, 1u, 120u);
        m_Settings.Transport.ProtocolVersion = uint16_t(m_Settings.Transport.ProtocolVersion * 31u + SessionProtocol);
        if (!Attach(scene, error)) return false;
        m_Conditioner = dynamic_cast<LinkConditioner*>(socket.get());
        *m_Impl = Impl();
        m_Impl->Server = std::make_unique<ServerTransport>();
        const Address local = socket->GetLocalAddress();
        if (!m_Impl->Server->Start(std::move(socket), m_Settings.Transport))
        {
            m_Impl->Server.reset();
            Detach();
            if (error) *error = "the network's crypto library (libsodium) could not start";
            return false;
        }
        m_Impl->TickRate = m_Settings.TickRate;
        auto step = [](float v) { return std::isfinite(v) && v > 0 ? std::clamp(v, 1e-6f, 100.0f) : 0.0f; };
        m_Impl->Precision = { step(m_Settings.PositionPrecision), step(m_Settings.RotationPrecision), step(m_Settings.ScalePrecision) };
        m_Role = Role::Server;
        m_LocalClient = 0;
        // The scene's own networked entities: both sides have them (matched by UUID).
        for (auto e : scene.GetRegistry().view<NetworkIdentityComponent>()) scene.GetRegistry().get<NetworkIdentityComponent>(e).NetId = 0;
        AdoptSceneObjects(scene);
        m_Impl->SceneSet = { NetScene{} };
        Log(std::format("Server started on port {} ({} Hz, up to {} clients, {} scene objects{})", local.Port, m_Settings.TickRate, m_Settings.Transport.MaxClients,
                        m_Impl->Entities.size(), m_Settings.Host ? ", host plays as client 0" : ""));
        Log(std::format("Encrypted ({}); server key {}{}{}", CipherSuite, Crypto::ToHex(m_Impl->Server->GetPublicKey()),
                        Crypto::IsZero(settings.Transport.ServerSecretKey) ? " (a new one this run: clients cannot pin it)" : "",
                        m_Settings.Transport.Password.empty() ? "" : "; a password is required"));
        if (m_Settings.Host) Broadcast(Scenes(), "Net.ClientConnected", 0);
        return true;
    }

    bool Session::StartClient(Scene& scene, std::unique_ptr<Socket> socket, const Address& server, const SessionSettings& settings, uint32_t resumeId,
                              const Crypto::Key& resumeSecret, std::string* error)
    {
        Stop();
        if (!socket || !server.IsValid())
        {
            if (error) *error = "no socket or server address";
            return false;
        }
        m_Settings = settings;
        m_Settings.Host = false;
        m_Settings.Transport.ProtocolVersion = uint16_t(m_Settings.Transport.ProtocolVersion * 31u + SessionProtocol);
        if (!Attach(scene, error)) return false;
        m_Conditioner = dynamic_cast<LinkConditioner*>(socket.get());
        *m_Impl = Impl();
        m_Impl->Client = std::make_unique<ClientTransport>();
        if (!m_Impl->Client->Connect(std::move(socket), server, m_Settings.Transport, resumeId, resumeSecret))
        {
            m_Impl->Client.reset();
            Detach();
            if (error) *error = "the network's crypto library (libsodium) could not start";
            return false;
        }
        m_Role = Role::Client;
        m_LocalClient = 0;
        m_Reconnecting = false;
        for (auto e : scene.GetRegistry().view<NetworkIdentityComponent>()) scene.GetRegistry().get<NetworkIdentityComponent>(e).NetId = 0;
        AdoptSceneObjects(scene); // (the server's state names them)
        m_Impl->Have = { NetScene{} };
        Log(std::format("Connecting to {}{} - {}", server.ToString(), resumeId ? std::format(" (resuming client {})", resumeId) : std::string(),
                        Crypto::IsZero(m_Settings.Transport.PinnedServerKey) ? "the server's key is trusted on first use"
                                                                            : "server key pinned: " + Crypto::Fingerprint(m_Settings.Transport.PinnedServerKey)));
        return true;
    }

    void Session::Stop()
    {
        if (m_Role == Role::None && !m_Scene) return;
        if (m_Impl->Server)
        {
            m_Impl->Server->Stop();
            Log("Server stopped");
        }
        if (m_Impl->Client)
        {
            m_Impl->Client->Disconnect();
            Log("Disconnected");
        }
        m_Impl->Server.reset();
        m_Impl->Client.reset();
        m_Conditioner = nullptr;
        m_InputSource = {}; // (it may be a game module's lambda: the module may be unloaded next)
        m_Role = Role::None;
        Detach();
    }

    // ===================================================================== entities
    Entity Session::FindEntity(uint32_t netId) const
    {
        if (!m_Scene || !netId) return {};
        if (m_Role == Role::Client)
        {
            auto it = m_Impl->Locals.find(netId);
            return it == m_Impl->Locals.end() || it->second.Hidden ? Entity() : Lookup(it->second.Uuid);
        }
        auto it = m_Impl->Entities.find(netId);
        return it == m_Impl->Entities.end() ? Entity() : Lookup(it->second);
    }

    Entity Session::OwnedEntity(uint32_t client) const
    {
        if (!m_Scene) return {};
        Entity best;
        uint32_t bestId = UINT32_MAX;
        for (Scene* scene : Scenes())
        {
            auto& registry = scene->GetRegistry();
            for (auto e : registry.view<NetworkIdentityComponent>())
            {
                const auto& id = registry.get<NetworkIdentityComponent>(e);
                if (id.NetId && id.Owner == client && id.NetId < bestId && (client != 0 || !id.SceneObject))
                {
                    bestId = id.NetId;
                    best = { e, scene };
                }
            }
        }
        return best;
    }

    uint32_t Session::OwnerOf(Entity e) const
    {
        auto* id = e ? e.TryGetComponent<NetworkIdentityComponent>() : nullptr;
        return id ? id->Owner : 0;
    }

    bool Session::IsOwner(Entity e) const
    {
        auto* id = e ? e.TryGetComponent<NetworkIdentityComponent>() : nullptr;
        if (m_Role != Role::Client) return !id || id->Owner == 0;
        return id && id->NetId && id->Owner != 0 && id->Owner == m_LocalClient;
    }

    namespace {
        Entity Instantiate(Scene& scene, const std::string& prefab, const glm::vec3& position, uint32_t netId, uint32_t owner)
        {
            SceneSerializer::EntitySetReadOptions options;
            options.KeepPrefabLinks = false;
            std::vector<Entity> entities = PrefabCache::Instantiate(scene, Project::GetAssetFileSystemPath(prefab), options);
            if (entities.empty()) return {};
            Entity root = entities.front();
            root.GetComponent<TransformComponent>().Translation = position;
            auto& id = root.HasComponent<NetworkIdentityComponent>() ? root.GetComponent<NetworkIdentityComponent>() : root.AddComponent<NetworkIdentityComponent>();
            id.NetId = netId;
            id.Owner = owner;
            id.Prefab = prefab;
            id.SceneObject = false;
            if (!SceneManager::IsHeadless())
                for (Entity e : entities) scene.ResolveEntityAssets(e); // (only what came: not the whole scene again)
            scene.OnEntitiesSpawned(entities);
            return root;
        }
    }

    Entity Session::Spawn(const std::string& prefab, const glm::vec3& position, uint32_t owner)
    {
        if (m_Role != Role::Server || !m_Scene) return {};
        if (!ValidPrefabPath(prefab))
        {
            Log("Spawn: not a prefab path inside the assets: " + prefab);
            return {};
        }
        const uint32_t netId = m_Impl->NextNetId++;
        Entity e = Instantiate(*m_Scene, prefab, position, netId, owner);
        if (!e)
        {
            Log("Spawn: the prefab could not be read: " + prefab);
            return {};
        }
        m_Impl->Entities[netId] = e.GetUUID();
        return e;
    }

    bool Session::Despawn(Entity e)
    {
        if (m_Role != Role::Server || !m_Scene || !e) return false;
        auto* id = e.TryGetComponent<NetworkIdentityComponent>();
        if (!id || !id->NetId) return false;
        e.GetScene()->DestroyEntityDeferred(e);
        return true;
    }

    // ===================================================================== scenes
    namespace {
        void WriteSceneSet(Writer& w, uint32_t generation, const std::vector<NetScene>& set)
        {
            w.U8(uint8_t(Msg::SceneSet));
            w.VarU(generation);
            w.VarU(set.size());
            for (const NetScene& scene : set)
            {
                w.String(scene.Path);
                w.U8(scene.Additive ? 1 : 0);
                w.VarU(scene.Generation);
            }
        }
        // A client's scene matches the server's: the same file of the same change (the start scene: the same file,
        // or one side does not know its file).
        bool SameScene(const NetScene& have, const NetScene& want)
        {
            if (have.Additive != want.Additive) return false;
            if (want.Generation == 0 && have.Generation == 0) return want.Path.empty() || have.Path.empty() || want.Path == have.Path;
            return have.Path == want.Path && have.Generation == want.Generation;
        }
    }

    void Session::Announce()
    {
        Impl& s = *m_Impl;
        const double now = Now();
        s.Stats.SceneGeneration = s.Generation;
        Writer w;
        WriteSceneSet(w, s.Generation, s.SceneSet);
        for (auto& [client, r] : s.Clients)
        {
            // Not ready until it says so: no snapshots meanwhile; the next one is a full one.
            r.Ready = false;
            r.ToldAt = now;
            r.Deadline = now + m_Settings.SceneLoadTimeout;
            r.History.clear();
            r.HasAck = false;
            r.Inputs.clear();
            if (r.Connected) s.Server->Send(client, w.Data(), true);
        }
        std::string list;
        for (const NetScene& scene : s.SceneSet) list += std::format("{}{}{}", list.empty() ? "" : ", ", scene.Path, scene.Additive ? " (additive)" : "");
        Log(std::format("Scene generation {}: {} - {} client(s) told", s.Generation, list, s.Clients.size()));
    }

    bool Session::LoadScene(const std::string& path, LoadSceneMode mode, std::string* error)
    {
        auto fail = [&](std::string text) {
            if (error) *error = std::move(text);
            return false;
        };
        if (m_Role != Role::Server) return fail(m_Role == Role::Client ? "the server loads the scenes (a client follows)" : "no session");
        if (!m_Manager) return fail("the session follows no SceneManager (Session::Follow)");
        if (!ValidScenePath(path)) return fail("not a scene file inside the assets: " + path);
        Impl& s = *m_Impl;
        const bool additive = mode == LoadSceneMode::Additive;
        if (additive && std::any_of(s.SceneSet.begin(), s.SceneSet.end(), [&](const NetScene& n) { return n.Path == path; })) return fail("already loaded: " + path);
        Ref<AsyncOperation> op = m_Manager->LoadSceneAsync(std::filesystem::path(path), mode);
        if (!op) return fail("no such scene file: " + path);
        ++s.Generation;
        const NetScene scene{ path, additive, s.Generation };
        if (additive) s.SceneSet.push_back(scene);
        else s.SceneSet = { scene };
        s.SingleChange |= !additive;
        s.Loads.push_back({ op, scene });
        s.ServerReady = false;
        s.ServerToldAt = Now();
        Announce();
        return true;
    }

    bool Session::UnloadScene(const std::string& path, std::string* error)
    {
        Impl& s = *m_Impl;
        auto it = std::find_if(s.SceneSet.begin() + (s.SceneSet.empty() ? 0 : 1), s.SceneSet.end(), [&](const NetScene& n) { return n.Path == path; });
        if (m_Role != Role::Server || !m_Manager || it == s.SceneSet.end())
        {
            if (error) *error = m_Role != Role::Server ? "the server unloads the scenes" : "not an additive scene of the session: " + path;
            return false;
        }
        s.SceneSet.erase(it); // (before the unload's event: it is not taken for the game's own)
        if (!m_Manager->UnloadScene(path))
        {
            if (error) *error = "the scene manager has no such scene: " + path;
            return false;
        }
        ++s.Generation;
        Announce();
        return true;
    }

    uint32_t Session::GetSceneGeneration() const { return m_Role == Role::Client ? m_Impl->HaveGen : m_Impl->Generation; }
    std::vector<NetScene> Session::GetScenes() const { return m_Role == Role::Client ? m_Impl->Want : m_Impl->SceneSet; }
    bool Session::IsSceneReady() const { return m_Role == Role::Client ? m_Impl->Told && m_Impl->HaveGen == m_Impl->WantGen && m_Impl->ReadySent : m_Impl->ServerReady; }

    SceneLoadState Session::GetSceneLoad() const
    {
        SceneLoadState st;
        const Impl& s = *m_Impl;
        if (m_Role != Role::Client || !s.Told || s.HaveGen == s.WantGen) return st;
        st.Loading = true;
        st.Generation = s.WantGen;
        st.Path = s.Loading ? s.LoadingScene.Path : (s.Want.empty() ? std::string() : s.Want.front().Path);
        st.Progress = s.Loading ? s.Loading->GetProgress() : 0.0f;
        st.Seconds = Now() - s.TellTime;
        return st;
    }

    void Session::ServerSceneChanged(double now)
    {
        Impl& s = *m_Impl;
        s.SceneChanged = false;
        s.ServerReady = true;
        ++s.Stats.SceneChanges;
        s.Stats.LastSceneLoadMs = (now - s.ServerToldAt) * 1000.0;
        // What went with the old scenes is forgotten (not "destroyed": the clients' scenes went too); what lives on
        // (the DontDestroyOnLoad scene) keeps its network id.
        for (auto it = s.Entities.begin(); it != s.Entities.end();)
            it = Lookup(it->second) ? std::next(it) : s.Entities.erase(it);
        s.Current.clear();
        s.Rewind.clear(); // (the old scenes' hitboxes)
        if (s.SingleChange) s.DestroyedSceneObjects.clear();
        s.SingleChange = false;
        for (auto& [client, r] : s.Clients)
        {
            r.History.clear();
            r.HasAck = false;
        }
        Log(std::format("Scene generation {} is in on the server ({:.0f} ms); {} networked entities live on", s.Generation, s.Stats.LastSceneLoadMs, s.Entities.size()));
    }

    void Session::ClientSceneChanged(double now)
    {
        Impl& s = *m_Impl;
        const bool changed = s.HaveGen != s.WantGen;
        s.HaveGen = s.WantGen;
        s.Stats.SceneGeneration = s.HaveGen;
        if (!changed) return;
        ++s.Stats.SceneChanges;
        s.Stats.LastSceneLoadMs = (now - s.TellTime) * 1000.0;
        // A new start: no baselines, no samples; the entities that live on (DontDestroyOnLoad) keep their network id.
        s.Received.clear();
        s.HaveApplied = false;
        s.Gone.clear();
        s.Pending.clear();
        for (auto it = s.Locals.begin(); it != s.Locals.end();)
        {
            if (!it->second.Uuid || !Lookup(it->second.Uuid)) it = s.Locals.erase(it);
            else
            {
                it->second.Samples.clear();
                ++it;
            }
        }
        Log(std::format("Scene generation {} loaded ({:.0f} ms since the server said so)", s.HaveGen, s.Stats.LastSceneLoadMs));
        Broadcast(Scenes(), "Net.SceneLoaded", m_LocalClient);
    }

    void Session::ClientScenePump(double now)
    {
        Impl& s = *m_Impl;
        if (!s.Told || !s.Client->IsConnected()) return;
        if (s.Loading)
        {
            if (!s.Loading->IsDone()) return;
            if (s.Loading->HasFailed())
            {
                if (!s.LoadFailed) Log(std::format("The server's scene {} could not be loaded: {}", s.LoadingScene.Path, s.Loading->GetError()));
                s.LoadFailed = true;
                s.Loading.reset();
                return; // (the server gives up on this client after its scene load timeout)
            }
            if (s.LoadingScene.Additive) s.Have.push_back(s.LoadingScene);
            else s.Have = { s.LoadingScene };
            s.Loading.reset();
        }
        if (s.LoadFailed) return;
        auto start = [&](const NetScene& scene) {
            if (!m_Manager)
            {
                if (!s.NoManagerWarned) Log("The server's scenes cannot be loaded here: the session follows no SceneManager");
                s.NoManagerWarned = true;
                return;
            }
            s.Loading = m_Manager->LoadSceneAsync(std::filesystem::path(scene.Path), scene.Additive ? LoadSceneMode::Additive : LoadSceneMode::Single);
            s.LoadingScene = scene;
            if (!s.Loading)
            {
                Log("The server's scene is not in this game's files: " + scene.Path);
                s.LoadFailed = true;
            }
            else Log(std::format("Loading the server's scene {} (generation {})", scene.Path, s.WantGen));
        };
        if (s.Want.empty()) return;
        if (s.Have.empty() || !SameScene(s.Have.front(), s.Want.front())) return start(s.Want.front());
        for (size_t i = 1; i < s.Want.size(); ++i)
            if (std::none_of(s.Have.begin() + 1, s.Have.end(), [&](const NetScene& h) { return SameScene(h, s.Want[i]); })) return start(s.Want[i]);
        for (size_t i = 1; i < s.Have.size(); ++i)
            if (std::none_of(s.Want.begin() + 1, s.Want.end(), [&](const NetScene& w) { return SameScene(s.Have[i], w); }))
            {
                if (m_Manager) m_Manager->UnloadScene(s.Have[i].Path);
                s.Have.erase(s.Have.begin() + std::ptrdiff_t(i));
                return;
            }
        // It has what the server has: ready.
        if (s.HaveGen != s.WantGen) ClientSceneChanged(now);
        if (!s.ReadySent)
        {
            Writer w;
            w.U8(uint8_t(Msg::SceneReady));
            w.VarU(s.WantGen);
            if (s.Client->Send(w.Data(), true)) s.ReadySent = true;
        }
    }

    // ===================================================================== lag compensation
    uint64_t Session::ViewStamp() const
    {
        const Impl& s = *m_Impl;
        if (m_Role != Role::Client || !s.HaveOffset) return 0;
        const double delay = s.Stats.InterpolationDelay > 0 ? s.Stats.InterpolationDelay : 0.1;
        const double view = Now() - s.ServerOffset - delay;
        return view > 0 ? uint64_t(view * ViewStampsPerTick * double(s.TickRate)) : 0;
    }

    double Session::GetServerTime() const { return double(m_Impl->Tick) / double(std::max(1u, m_Impl->TickRate)); }

    double Session::ViewTimeOf(uint32_t client, bool* clamped) const
    {
        const Impl& s = *m_Impl;
        const double now = GetServerTime();
        double view = now;
        if (client && client == s_RpcSender && s_RpcViewTime >= 0) view = s_RpcViewTime;
        else if (auto it = s.Clients.find(client); it != s.Clients.end() && it->second.ViewTime >= 0) view = it->second.ViewTime;
        const double oldest = now - std::max(0.0, m_Settings.MaxRewindSeconds);
        if (clamped) *clamped = view < oldest - 1e-9;
        return std::clamp(view, oldest, now);
    }

    std::vector<std::pair<Entity, Pose>> Session::RewoundPoses(uint32_t client, double* seconds)
    {
        Impl& s = *m_Impl;
        const double at = ViewTimeOf(client);
        if (seconds) *seconds = GetServerTime() - at;
        // The two recorded ticks around `at`.
        const Impl::RewindFrame* before = nullptr;
        const Impl::RewindFrame* after = nullptr;
        for (const auto& frame : s.Rewind)
        {
            if (frame.Time <= at) before = &frame;
            if (frame.Time >= at)
            {
                after = &frame;
                break;
            }
        }
        std::vector<std::pair<Entity, Pose>> out;
        for (Scene* scene : Scenes())
        {
            auto& reg = scene->GetRegistry();
            for (auto e : reg.view<NetworkIdentityComponent>())
            {
                Entity ent{ e, scene };
                const auto& id = reg.get<NetworkIdentityComponent>(e);
                if (!id.NetId || !HasHitbox(ent)) continue;
                const auto& t = reg.get<TransformComponent>(e);
                Pose pose{ t.Translation, t.Rotation, t.Scale };
                // The client's own entities are where it has them now (predicted); the others where it saw them.
                if (id.Owner != client || client == 0)
                {
                    const Pose* a = before ? before->Find(id.NetId) : nullptr;
                    const Pose* b = after ? after->Find(id.NetId) : nullptr;
                    if (a && b) pose = after->Time > before->Time ? Mix(*a, *b, float((at - before->Time) / (after->Time - before->Time))) : *a;
                    else if (a) pose = *a;
                    else if (b) pose = *b;
                }
                out.push_back({ ent, pose });
            }
        }
        return out;
    }

    RewoundHit Session::RewoundRaycast(uint32_t client, const glm::vec3& origin, const glm::vec3& direction, float maxDistance, Entity ignore, bool compensate)
    {
        const double start = Seconds();
        RewoundHit hit;
        if (m_Role == Role::Client) return hit;
        double seconds = 0;
        std::vector<std::pair<Entity, Pose>> poses;
        if (compensate && m_Role == Role::Server) poses = RewoundPoses(client, &seconds);
        else
            for (Scene* scene : Scenes())
                for (auto e : scene->GetRegistry().view<NetworkIdentityComponent, TransformComponent>())
                    if (Entity ent{ e, scene }; HasHitbox(ent))
                    {
                        const auto& t = ent.GetComponent<TransformComponent>();
                        poses.push_back({ ent, Pose{ t.Translation, t.Rotation, t.Scale } });
                    }
        if (compensate && m_Role == Role::Server) ViewTimeOf(client, &hit.Clamped);
        hit.RewoundSeconds = seconds;
        float best = maxDistance;
        Hitbox struck;
        for (const auto& [ent, pose] : poses)
        {
            if (ent == ignore) continue;
            const Hitbox box = HitboxOf(ent, pose);
            float distance = 0;
            if (Raycast(box, origin, direction, best, distance) && (!hit.Hit || distance < hit.Distance))
            {
                hit.Hit = true;
                hit.Target = ent;
                hit.Distance = distance;
                best = distance;
                struck = box;
            }
        }
        if (hit.Hit)
        {
            const glm::vec3 d = struck.Is2D() ? glm::vec3(glm::normalize(glm::vec2(direction)), 0.0f) : glm::normalize(direction);
            hit.Point = (struck.Is2D() ? glm::vec3(glm::vec2(origin), struck.Center.z) : origin) + d * hit.Distance;
        }
        Impl& s = *m_Impl;
        if (compensate && m_Role == Role::Server)
        {
            ++s.Stats.Rewinds; // (the rewound ones: a check against now is no rewind)
            s.Stats.LastRewindSeconds = seconds;
            const double us = (Seconds() - start) * 1e6;
            s.Stats.RewindUs += (us - s.Stats.RewindUs) / double(std::min<uint64_t>(s.Stats.Rewinds, 100));
        }
        if (m_ShowLagCompensation && compensate && m_Role == Role::Server)
        {
            // The ray, every hitbox where the shooter saw it (cyan) and where it is now (red), the hit.
            const float shown = 1.5f;
            const glm::vec3 d = glm::length(direction) > 0 ? glm::normalize(direction) : glm::vec3(1, 0, 0);
            DebugDraw::Line(origin, origin + d * (hit.Hit ? hit.Distance : maxDistance), hit.Hit ? DebugColor::Yellow : DebugColor::Gray, shown, false);
            // The target: the one hit, else the hitbox the ray passed closest to (where the shooter saw it).
            Entity shown_target = hit.Target;
            Pose shown_pose;
            float closest = std::numeric_limits<float>::max();
            for (const auto& [ent, pose] : poses)
            {
                if (ent == ignore) continue;
                const glm::vec3 to = pose.Position - origin;
                const float along = std::clamp(glm::dot(to, d), 0.0f, maxDistance);
                const float off = glm::length(to - d * along);
                if (ent == hit.Target || (!hit.Hit && off < closest))
                {
                    closest = off;
                    shown_target = ent;
                    shown_pose = pose;
                    if (ent == hit.Target) break;
                }
            }
            if (shown_target)
            {
                const auto& t = shown_target.GetComponent<TransformComponent>();
                const Hitbox then = HitboxOf(shown_target, shown_pose), now = HitboxOf(shown_target, Pose{ t.Translation, t.Rotation, t.Scale });
                DrawHitbox(now, DebugColor::Red, shown);
                DrawHitbox(then, hit.Hit ? DebugColor::Green : DebugColor::Cyan, shown);
                DebugDraw::Line(then.Center, now.Center, DebugColor::White, shown, false);
            }
            if (hit.Hit && seconds > 0)
            {
                DebugDraw::Cross(hit.Point, 0.3f, DebugColor::Green, shown, false);
                DebugDraw::Text(hit.Point + glm::vec3(0.3f, 0.5f, 0.0f), std::format("rewound {:.0f} ms{}", seconds * 1000.0, hit.Clamped ? " (capped)" : ""),
                                DebugColor::Green, shown);
            }
        }
        return hit;
    }

    Session::RewindScope::RewindScope(Session& session, uint32_t client)
    {
        for (auto& [ent, pose] : session.RewoundPoses(client, &m_Seconds))
        {
            auto& t = ent.GetComponent<TransformComponent>();
            m_Saved.push_back({ ent, Pose{ t.Translation, t.Rotation, t.Scale } });
            t.Translation = pose.Position;
            t.Rotation = pose.Rotation;
            t.Scale = pose.Scale;
        }
    }

    Session::RewindScope::~RewindScope()
    {
        for (auto& [ent, pose] : m_Saved)
            if (ent)
            {
                auto& t = ent.GetComponent<TransformComponent>();
                t.Translation = pose.Position;
                t.Rotation = pose.Rotation;
                t.Scale = pose.Scale;
            }
    }

    // ===================================================================== RPCs
    bool Session::Call(Entity entity, const std::string& name, const json& args, bool graph, std::string* error)
    {
        std::string why;
        auto fail = [&](std::string text) {
            if (error) *error = text;
            return false;
        };
        RpcTarget t;
        if (!Resolve(entity, name, graph, t, why) || !CheckArgs(t, args, why)) return fail(why);
        auto* id = entity.TryGetComponent<NetworkIdentityComponent>();
        const uint32_t netId = id ? id->NetId : 0;
        auto encode = [&](Msg type, uint8_t flags, std::vector<uint8_t>& out) {
            Writer w;
            w.U8(uint8_t(type));
            w.VarU(netId);
            w.U8(flags);
            w.String(name);
            if (type == Msg::ServerRpc) w.VarU(ViewStamp()); // lag compensation: when this client saw the world
            // Entity arguments by network id (a spawned entity's UUID is this side's own).
            json wire = args;
            const auto kinds = RefKinds(t);
            for (size_t i = 0; i < kinds.size() && i < wire.size(); ++i)
                if (kinds[i]) wire[i] = RefOut(wire[i], kinds[i]);
            std::string e;
            if (!EncodeValue(w, wire, &e)) return fail("the arguments cannot be sent: " + e);
            out = std::move(w.Data());
            return true;
        };
        if (t.Kind == ScriptRpc::Server)
        {
            if (m_Role != Role::Client) return Run(t, name, args, m_LocalClient, why) || fail(why);
            if (!netId) return fail("the entity is not networked yet");
            if (!t.AnyClient && !IsOwner(entity)) return fail("a client calls server RPCs on the entities it owns only");
            std::vector<uint8_t> bytes;
            if (!encode(Msg::ServerRpc, graph ? RpcGraph : 0, bytes)) return false;
            if (!m_Impl->Client->Send(bytes, t.Reliable)) return fail("not connected");
            ++m_Impl->Stats.RpcsSent;
            return true;
        }
        if (m_Role == Role::Client) return fail(std::string(t.Kind == ScriptRpc::Client ? "Client" : "Multicast") + " RPCs are called by the server");
        if (m_Role == Role::None) return Run(t, name, args, 0, why) || fail(why);
        if (!netId) return fail("the entity is not networked yet");
        std::vector<uint8_t> bytes;
        if (!encode(Msg::Rpc, uint8_t((graph ? RpcGraph : 0) | (t.Kind == ScriptRpc::Multicast ? RpcMulticast : 0)), bytes)) return false;
        if (t.Kind == ScriptRpc::Client)
        {
            const uint32_t owner = id->Owner;
            if (owner == 0) return Run(t, name, args, 0, why) || fail(why); // the server's own (the host's player)
            if (!m_Impl->Server->Send(owner, bytes, t.Reliable)) return fail("the owner is not connected");
            ++m_Impl->Stats.RpcsSent;
            return true;
        }
        // Multicast: here, then every client that has (or is about to get) the entity.
        bool ok = Run(t, name, args, 0, why);
        for (auto& [client, remote] : m_Impl->Clients)
        {
            if (!remote.Connected || !remote.Ready) continue;
            const bool relevant = remote.History.empty() || remote.History.back().second.contains(netId);
            if (relevant && m_Impl->Server->Send(client, bytes, t.Reliable)) ++m_Impl->Stats.RpcsSent;
        }
        return ok || fail(why);
    }

    // ===================================================================== update
    void Session::BeforeUpdate(float dt)
    {
        if (!m_Scene || m_Role == Role::None) return;
        ZM_PROFILE_SCOPE("Network");
        Impl& s = *m_Impl;
        const double now = Now();
        const double tickDt = 1.0 / double(s.TickRate);
        if (!std::isfinite(dt) || dt < 0) dt = 0;

        if (m_Role == Role::Server)
        {
            const double start = Seconds();
            s.Server->Update(now);
            TransportEvent e;
            while (s.Server->Poll(e))
            {
                if (e.Type == TransportEvent::Kind::Connected)
                {
                    auto [it, fresh] = s.Clients.try_emplace(e.Client);
                    auto& r = it->second;
                    r.Id = e.Client;
                    r.Connected = true;
                    r.HasAck = false;
                    r.History.clear();
                    r.Inputs.clear();
                    r.RpcTokens = m_Settings.MaxRpcsPerSecond;
                    r.RpcRefill = now;
                    // Not in the game until it has the server's scenes (it says so: SceneReady); the game hears of a
                    // new client then (Net.ClientConnected).
                    r.Ready = false;
                    r.ToldAt = now;
                    r.Deadline = now + m_Settings.SceneLoadTimeout;
                    if (fresh) r.Announced = false;
                    Writer w;
                    w.U8(uint8_t(Msg::Welcome));
                    w.VarU(e.Client);
                    w.VarU(s.TickRate);
                    w.VarU(r.LastInput);
                    w.F32(s.Precision.x);
                    w.F32(s.Precision.y);
                    w.F32(s.Precision.z);
                    s.Server->Send(e.Client, w.Data(), true);
                    Writer scenes;
                    WriteSceneSet(scenes, s.Generation, s.SceneSet);
                    s.Server->Send(e.Client, scenes.Data(), true);
                    Log(std::format("Client {} {}", e.Client, fresh ? "connected" : "resumed its session"));
                }
                else if (e.Type == TransportEvent::Kind::Disconnected || e.Type == TransportEvent::Kind::Expired)
                {
                    auto it = s.Clients.find(e.Client);
                    if (it == s.Clients.end()) continue;
                    if (e.Type == TransportEvent::Kind::Disconnected && e.Resumable)
                    {
                        it->second.Connected = false;
                        Log(std::format("Client {} lost ({}); it may resume for {:.0f} s", e.Client, DisconnectReasonName(e.Reason), m_Settings.Transport.ResumeSeconds));
                        continue;
                    }
                    Log(std::format("Client {} left ({})", e.Client, e.Type == TransportEvent::Kind::Expired ? "did not come back" : DisconnectReasonName(e.Reason)));
                    const bool announced = it->second.Announced;
                    s.Clients.erase(it);
                    if (m_Settings.DespawnOwnedOnLeave)
                        for (Scene* scene : Scenes())
                            for (auto ent : scene->GetRegistry().view<NetworkIdentityComponent>())
                                if (auto& id = scene->GetRegistry().get<NetworkIdentityComponent>(ent); id.Owner == e.Client && id.NetId) scene->DestroyEntityDeferred({ ent, scene });
                    if (announced) Broadcast(Scenes(), "Net.ClientDisconnected", e.Client);
                }
                else if (e.Type == TransportEvent::Kind::Message)
                {
                    auto it = s.Clients.find(e.Client);
                    if (it == s.Clients.end()) continue;
                    auto& r = it->second;
                    Reader in(e.Payload.Data);
                    const uint8_t type = in.U8();
                    bool bad = !in.Ok();
                    if (type == uint8_t(Msg::ClientTick))
                    {
                        const uint32_t generation = uint32_t(in.VarU(32));
                        const uint64_t view = in.VarU(64);
                        const uint32_t ack = uint32_t(in.VarU(32));
                        const size_t count = in.Count(MaxInputsPerMessage);
                        const uint32_t first = count ? uint32_t(in.VarU(32)) : 0;
                        std::vector<std::pair<uint32_t, glm::vec2>> inputs;
                        for (size_t i = 0; i < count && in.Ok(); ++i)
                        {
                            const int16_t x = int16_t(in.U16()), y = int16_t(in.U16());
                            inputs.push_back({ first + uint32_t(i), DequantizeInput(x, y) });
                        }
                        bad = bad || !in.AtEnd();
                        if (!bad)
                        {
                            if (ack && ack <= s.Tick && (!r.HasAck || ack > r.AckedTick) &&
                                std::any_of(r.History.begin(), r.History.end(), [&](const auto& h) { return h.first == ack; }))
                            {
                                r.AckedTick = ack;
                                r.HasAck = true;
                            }
                            // Inputs of another scene generation (it was still loading) move nothing.
                            const bool current = r.Ready && generation == s.Generation;
                            if (view && current) r.ViewTime = double(view) / (ViewStampsPerTick * double(s.TickRate));
                            for (auto& [seq, v] : inputs)
                            {
                                if (glm::length(v) > 1.001f)
                                {
                                    ++r.InputsRejected;
                                    ++s.Stats.InputsRejected;
                                    continue;
                                }
                                if (!current) continue;
                                if (seq <= r.LastInput || seq > r.LastInput + MaxPendingInputs) continue;
                                if (r.Inputs.emplace(seq, v).second) ++s.Stats.InputsReceived;
                            }
                            while (r.Inputs.size() > 64) r.Inputs.erase(r.Inputs.begin());
                        }
                    }
                    else if (type == uint8_t(Msg::SceneReady))
                    {
                        const uint32_t generation = uint32_t(in.VarU(32));
                        bad = bad || !in.AtEnd();
                        if (!bad && generation == s.Generation && !r.Ready)
                        {
                            r.Ready = true;
                            r.ReadyGen = generation;
                            r.LoadMs = (now - r.ToldAt) * 1000.0;
                            r.History.clear();
                            r.HasAck = false;
                            Writer w;
                            w.U8(uint8_t(Msg::SceneStart));
                            w.VarU(generation);
                            w.VarU(s.DestroyedSceneObjects.size());
                            for (uint64_t uuid : s.DestroyedSceneObjects) w.U64(uuid);
                            s.Server->Send(e.Client, w.Data(), true);
                            Log(std::format("Client {} is ready for scene generation {} ({:.0f} ms)", e.Client, generation, r.LoadMs));
                        }
                    }
                    else if (type == uint8_t(Msg::ServerRpc))
                    {
                        const uint32_t netId = uint32_t(in.VarU(32));
                        const uint8_t flags = in.U8();
                        const std::string name = in.String(64);
                        const uint64_t view = in.VarU(64);
                        json args;
                        bad = bad || !in.Ok() || (flags & ~RpcGraph) || !DecodeValue(in, args) || !in.AtEnd() || !args.is_array();
                        if (!bad)
                        {
                            // One second of burst at the per-client rate.
                            r.RpcTokens = std::min(m_Settings.MaxRpcsPerSecond, r.RpcTokens + (now - r.RpcRefill) * m_Settings.MaxRpcsPerSecond);
                            r.RpcRefill = now;
                            std::string why;
                            RpcTarget t;
                            Entity target = FindEntity(netId);
                            auto* id = target ? target.TryGetComponent<NetworkIdentityComponent>() : nullptr;
                            if (r.RpcTokens < 1.0) why = "rate limit";
                            else if (!id) why = "no such entity";
                            else if (!Resolve(target, name, flags & RpcGraph, t, why)) {}
                            else if (t.Kind != ScriptRpc::Server) why = "not a server RPC";
                            else if (!t.AnyClient && id->Owner != e.Client) why = "the client does not own the entity";
                            else
                            {
                                // Entity arguments by network id: this side's entity (one it does not have: 0).
                                const auto kinds = RefKinds(t);
                                bool unresolved = false;
                                for (size_t i = 0; i < kinds.size() && args.is_array() && i < args.size(); ++i)
                                    if (kinds[i]) args[i] = RefIn(args[i], unresolved);
                                CheckArgs(t, args, why);
                            }
                            if (r.RpcTokens >= 1.0) r.RpcTokens -= 1.0;
                            if (why.empty())
                            {
                                ++s.Stats.RpcsReceived;
                                const double previousView = s_RpcViewTime;
                                s_RpcViewTime = view ? double(view) / (ViewStampsPerTick * double(s.TickRate)) : -1.0;
                                if (!Run(t, name, args, e.Client, why)) Log(std::format("RPC {} from client {} failed: {}", name, e.Client, why));
                                s_RpcViewTime = previousView;
                            }
                            else
                            {
                                ++s.Stats.RpcsRejected;
                                if (++r.RpcsRejected <= 8) Log(std::format("RPC {} from client {} rejected: {}", name, e.Client, why));
                            }
                        }
                    }
                    else bad = true;
                    if (bad)
                    {
                        ++s.Stats.MalformedMessages;
                        if (++r.Malformed > MaxMalformed)
                        {
                            Log(std::format("Client {} kicked: malformed messages", e.Client));
                            s.Server->Kick(e.Client, DisconnectReason::Malformed);
                        }
                    }
                }
            }
            // Scenes: the server's own loads, the clients that take too long, what the game hears of.
            for (auto it = s.Loads.begin(); it != s.Loads.end();)
            {
                if (!it->Op->IsDone())
                {
                    ++it;
                    continue;
                }
                if (it->Op->HasFailed())
                {
                    Log(std::format("The scene {} could not be loaded: {}", it->Scene.Path, it->Op->GetError()));
                    std::erase(s.SceneSet, it->Scene);
                    it = s.Loads.erase(it);
                    ++s.Generation;
                    Announce();
                    continue;
                }
                it = s.Loads.erase(it);
                s.SceneChanged = true;
            }
            if (s.SceneChanged && s.Loads.empty()) ServerSceneChanged(now);
            for (auto& [client, r] : s.Clients)
                if (r.Connected && !r.Ready && now > r.Deadline && s.Server->HasClient(client))
                {
                    Log(std::format("Client {} did not load scene generation {} in {:.0f} s: kicked", client, s.Generation, m_Settings.SceneLoadTimeout));
                    ++s.Stats.LoadTimeouts;
                    r.Deadline = now + 1e9;
                    s.Server->Kick(client, DisconnectReason::LoadTimeout);
                }
            if (s.ServerReady)
            {
                if (m_Settings.Host && s.HostEventGen != s.Generation)
                {
                    s.HostEventGen = s.Generation;
                    Broadcast(Scenes(), "Net.SceneLoaded", 0);
                }
                for (auto& [client, r] : s.Clients)
                {
                    if (!r.Ready || !r.Connected) continue;
                    if (!r.Announced)
                    {
                        r.Announced = true;
                        r.EventGen = r.ReadyGen;
                        Broadcast(Scenes(), "Net.ClientConnected", client);
                    }
                    else if (r.EventGen != r.ReadyGen)
                    {
                        r.EventGen = r.ReadyGen;
                        Broadcast(Scenes(), "Net.SceneLoaded", client);
                    }
                }
            }
            // Fixed ticks: the clients' inputs move the entities they own.
            s.Accumulator = std::min(s.Accumulator + dt, tickDt * 5);
            while (s.Accumulator >= tickDt - 1e-9)
            {
                s.Accumulator -= tickDt;
                ++s.Tick;
                s.Ticked = true;
                std::map<uint32_t, std::vector<Entity>> predicted;
                for (Scene* scene : Scenes())
                {
                    auto& reg = scene->GetRegistry();
                    for (auto ent : reg.view<NetworkIdentityComponent, NetworkTransformComponent>())
                        if (reg.get<NetworkTransformComponent>(ent).Mode == NetworkTransformComponent::SyncMode::Predict && reg.get<NetworkIdentityComponent>(ent).NetId)
                            predicted[reg.get<NetworkIdentityComponent>(ent).Owner].push_back({ ent, scene });
                }
                auto move = [&](const std::vector<Entity>& list, glm::vec2 input) {
                    for (Entity ent : list)
                    {
                        auto& t = ent.GetComponent<TransformComponent>();
                        // (On the precision's grid: the owning client predicts exactly this.)
                        t.Translation = Snap(Move(ent.GetComponent<NetworkTransformComponent>(), t.Translation, input, float(tickDt)), s.Precision.x);
                    }
                };
                for (auto& [client, r] : s.Clients)
                {
                    auto list = predicted.find(client);
                    if (r.Inputs.empty())
                    {
                        if (list != predicted.end() && r.Connected) ++s.Stats.InputsMissed;
                        continue;
                    }
                    // Exactly one input a tick (a client cannot move faster by sending more); a backlog is cut short.
                    while (r.Inputs.size() > 6) r.Inputs.erase(r.Inputs.begin());
                    auto next = r.Inputs.begin();
                    r.LastInput = next->first;
                    const glm::vec2 input = next->second;
                    r.Inputs.erase(next);
                    if (list != predicted.end()) move(list->second, input);
                }
                if (m_Settings.Host)
                    if (auto list = predicted.find(0); list != predicted.end() && !list->second.empty())
                    {
                        Entity first = list->second.front();
                        const auto& nt = first.GetComponent<NetworkTransformComponent>();
                        move(list->second, m_InputSource ? m_InputSource(first) : Input::GetVector(nt.MoveAction.empty() ? m_Settings.MoveAction : nt.MoveAction));
                    }
            }
            s.TickWork += Seconds() - start;
            return;
        }

        // ---- client
        s.Client->Update(now);
        TransportEvent e;
        while (s.Client->Poll(e))
        {
            if (e.Type == TransportEvent::Kind::Connected)
            {
                m_LocalClient = e.Client;
                m_Reconnecting = false;
                s.Received.clear(); // the server starts this connection without baselines
                s.Welcomed = false;
                Log(std::format("Connected to {} as client {}{}", s.Client->GetServer().ToString(), e.Client, e.Resumed ? " (session resumed)" : ""));
            }
            else if (e.Type == TransportEvent::Kind::Disconnected)
            {
                m_LastReason = e.Reason;
                const bool retry = e.Reason == DisconnectReason::Timeout || (m_Reconnecting && e.Reason == DisconnectReason::HandshakeFailed);
                if (retry && !m_Reconnecting) s.ReconnectUntil = now + m_Settings.ReconnectSeconds;
                if (retry && now < s.ReconnectUntil && s.Client->Reconnect())
                {
                    if (!m_Reconnecting) Log(std::format("Connection lost ({}); reconnecting", DisconnectReasonName(e.Reason)));
                    m_Reconnecting = true;
                }
                else
                {
                    m_Reconnecting = false;
                    Log(std::format("Disconnected: {}", DisconnectReasonName(e.Reason)));
                }
            }
            else if (e.Type == TransportEvent::Kind::Message)
            {
                Reader in(e.Payload.Data);
                const uint8_t type = in.U8();
                if (type == uint8_t(Msg::Welcome))
                {
                    const uint32_t id = uint32_t(in.VarU(32));
                    const uint32_t rate = uint32_t(in.VarU(8));
                    const uint32_t lastInput = uint32_t(in.VarU(32));
                    glm::vec3 precision{ in.F32(), in.F32(), in.F32() };
                    auto valid = [](float v) { return v == 0.0f || (v >= 1e-6f && v <= 100.0f); };
                    if (!in.AtEnd() || rate == 0 || rate > 120 || id != m_LocalClient || !valid(precision.x) || !valid(precision.y) || !valid(precision.z))
                    {
                        ++s.Stats.MalformedMessages;
                        continue;
                    }
                    s.Precision = precision;
                    s.TickRate = rate;
                    s.InputSeq = std::max(s.InputSeq, lastInput);
                    s.Welcomed = true;
                }
                else if (type == uint8_t(Msg::SceneSet))
                {
                    const uint32_t generation = uint32_t(in.VarU(32));
                    const size_t count = in.Count(MaxScenes);
                    std::vector<NetScene> set;
                    for (size_t i = 0; i < count && in.Ok(); ++i)
                    {
                        NetScene scene;
                        scene.Path = in.String(256);
                        const uint8_t additive = in.U8();
                        scene.Generation = uint32_t(in.VarU(32));
                        scene.Additive = additive == 1;
                        if (additive > 1 || (!scene.Path.empty() && !ValidScenePath(scene.Path)) || scene.Additive != (i > 0)) in.Fail();
                        set.push_back(std::move(scene));
                    }
                    if (!in.AtEnd() || set.empty())
                    {
                        ++s.Stats.MalformedMessages;
                        continue;
                    }
                    if (!s.Told || generation != s.WantGen) s.TellTime = now;
                    s.Told = true;
                    s.WantGen = generation;
                    s.Want = std::move(set);
                    s.ReadySent = false;
                    s.LoadFailed = false;
                }
                else if (type == uint8_t(Msg::SceneStart))
                {
                    const uint32_t generation = uint32_t(in.VarU(32));
                    const size_t destroyed = in.Count(65536);
                    std::vector<uint64_t> gone;
                    for (size_t i = 0; i < destroyed && in.Ok(); ++i) gone.push_back(in.U64());
                    if (!in.AtEnd())
                    {
                        ++s.Stats.MalformedMessages;
                        continue;
                    }
                    // The scene objects the server destroyed before this client came in.
                    if (generation == s.HaveGen)
                        for (uint64_t uuid : gone)
                            if (Entity ent = Lookup(UUID(uuid)); ent && ent.HasComponent<NetworkIdentityComponent>() && ent.GetComponent<NetworkIdentityComponent>().SceneObject)
                                ent.GetScene()->DestroyEntityDeferred(ent);
                }
                else if (type == uint8_t(Msg::Snapshot))
                {
                    const uint32_t generation = uint32_t(in.VarU(32));
                    const uint32_t tick = uint32_t(in.VarU(32)), base = uint32_t(in.VarU(32)), lastInput = uint32_t(in.VarU(32));
                    const WorldState* baseline = nullptr;
                    static const WorldState empty;
                    // Only the snapshots of the scenes this side has loaded (an old one may still be on its way).
                    bool drop = !in.Ok() || generation != s.HaveGen || s.HaveGen != s.WantGen || !s.Told || !s.Welcomed;
                    if (!drop && base)
                    {
                        auto found = std::find_if(s.Received.begin(), s.Received.end(), [&](const auto& r) { return r.first == base; });
                        if (found == s.Received.end()) drop = true;
                        else baseline = &found->second;
                    }
                    if (!drop && std::any_of(s.Received.begin(), s.Received.end(), [&](const auto& r) { return r.first == tick; })) drop = true;
                    if (drop || base >= tick)
                    {
                        ++s.Stats.SnapshotsDropped;
                        continue;
                    }
                    WorldState state = baseline ? *baseline : empty;
                    const size_t removed = in.Count(65536);
                    for (size_t i = 0; i < removed && in.Ok(); ++i)
                    {
                        const uint64_t code = in.VarU(33); // network id << 1 | destroyed on the server
                        // (Only for an entity still here: the same removal comes again in later deltas until the server
                        // has the ack, and a mark for an entity already gone was never cleaned up - one id per destroyed
                        // entity for the whole session.)
                        if ((code & 1) && s.Locals.contains(uint32_t(code >> 1))) s.Gone.insert(uint32_t(code >> 1));
                        state.erase(uint32_t(code >> 1));
                    }
                    const size_t entries = in.Count(65536);
                    for (size_t i = 0; i < entries && in.Ok(); ++i)
                    {
                        const uint32_t netId = uint32_t(in.VarU(32));
                        const uint8_t flags = in.U8();
                        auto existing = state.find(netId);
                        if (!netId || (flags & ~127) || (!(flags & 32) && existing == state.end()))
                        {
                            in.Fail();
                            break;
                        }
                        auto next = std::make_shared<EntityState>(existing != state.end() && !(flags & 32) ? *existing->second : EntityState());
                        next->NetId = netId;
                        if (flags & 32)
                        {
                            const uint8_t kind = in.U8();
                            if (kind == 0) next->SceneId = in.U64();
                            else if (kind == 1)
                            {
                                next->Prefab = in.String(256);
                                if (!ValidPrefabPath(next->Prefab)) in.Fail();
                            }
                            else in.Fail();
                            auto names = std::make_shared<std::vector<std::string>>(in.Count(MaxFields));
                            for (auto& n : *names) n = in.String(64);
                            next->Names = names;
                            next->Fields.assign(names->size(), json());
                        }
                        if (flags & 16) next->Owner = uint32_t(in.VarU(32));
                        if (flags & 64) next->Persistent = in.U8() != 0;
                        // A transform part: floats, or (quantized) its steps' change from the baseline (absolute when
                        // the entity is new).
                        auto part = [&](uint8_t bit, float step, glm::vec3& value, glm::i64vec3& steps) {
                            if (!(flags & bit)) return;
                            if (step <= 0)
                            {
                                value = { in.F32(), in.F32(), in.F32() };
                                return;
                            }
                            const glm::i64vec3 from = (flags & 32) ? glm::i64vec3(0) : steps;
                            for (int axis = 0; axis < 3; ++axis)
                            {
                                const int64_t delta = in.VarI();
                                if (std::abs(delta) > (int64_t(1) << 50)) in.Fail();
                                steps[axis] = from[axis] + delta;
                            }
                            value = DequantizeVec(steps, step);
                        };
                        part(1, s.Precision.x, next->Position, next->QPosition);
                        part(2, s.Precision.y, next->Rotation, next->QRotation);
                        part(4, s.Precision.z, next->Scale, next->QScale);
                        if (flags & 8)
                        {
                            const size_t changed = in.Count(MaxFields);
                            for (size_t f = 0; f < changed && in.Ok(); ++f)
                            {
                                const size_t index = size_t(in.VarU(16));
                                json value;
                                if (index >= next->Fields.size() || !DecodeValue(in, value, FieldLimits)) in.Fail();
                                else next->Fields[index] = std::move(value);
                            }
                        }
                        if (in.Ok()) state[netId] = std::move(next);
                    }
                    if (!in.AtEnd())
                    {
                        ++s.Stats.MalformedMessages;
                        ++s.Stats.SnapshotsDropped;
                        continue;
                    }
                    ++s.Stats.SnapshotsReceived;
                    s.Stats.SnapshotBytes += e.Payload.Data.size();
                    s.NewestTick = std::max(s.NewestTick, tick);
                    // The server's clock: our time minus the snapshot's tick time, smoothed.
                    const double sample = now - double(tick) / double(s.TickRate);
                    if (!s.HaveOffset || std::abs(sample - s.ServerOffset) > 0.5) s.ServerOffset = sample;
                    else s.ServerOffset += (sample - s.ServerOffset) * (sample < s.ServerOffset ? 0.2 : 0.02);
                    s.HaveOffset = true;
                    // Interpolation samples of everything in it.
                    for (const auto& [netId, st] : state)
                    {
                        auto& local = s.Locals[netId];
                        const double time = double(tick) / double(s.TickRate);
                        if (!local.Samples.empty() && local.Samples.back().Time >= time)
                        {
                            // An older snapshot (reordered): slot it in.
                            auto at = std::find_if(local.Samples.begin(), local.Samples.end(), [&](const Impl::Sample& x) { return x.Time >= time; });
                            if (at != local.Samples.end() && at->Time != time) local.Samples.insert(at, { time, st->Position, st->Rotation, st->Scale });
                        }
                        else local.Samples.push_back({ time, st->Position, st->Rotation, st->Scale });
                        while (local.Samples.size() > 32) local.Samples.pop_front();
                    }
                    if (m_Settings.StateLogEvery && tick % m_Settings.StateLogEvery == 0) ZM_CORE_INFO("{}", StateLine(tick, state));
                    s.Received.push_back({ tick, std::move(state) });
                    std::sort(s.Received.begin(), s.Received.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                    while (s.Received.size() > ReceivedSize) s.Received.pop_front();
                    if (s.HaveApplied && tick <= s.AppliedTick) continue;
                    s.HaveApplied = true;
                    s.AppliedTick = tick;
                    s.Stats.Tick = tick;
                    const WorldState& applied = std::find_if(s.Received.begin(), s.Received.end(), [&](const auto& r) { return r.first == tick; })->second;
                    // Spawn / update / despawn to match the server's state.
                    for (const auto& [netId, st] : applied)
                    {
                        auto& local = s.Locals[netId];
                        Entity ent = local.Uuid ? Lookup(local.Uuid) : Entity();
                        if (!ent)
                        {
                            if (st->SceneId)
                            {
                                ent = Lookup(UUID(st->SceneId));
                                if (ent && !ent.HasComponent<NetworkIdentityComponent>()) ent = {};
                            }
                            else ent = Instantiate(*m_Scene, st->Prefab, st->Position, netId, st->Owner);
                            if (!ent)
                            {
                                local.Uuid = 0;
                                continue;
                            }
                            local.Uuid = ent.GetUUID();
                            local.SceneObject = st->SceneId != 0;
                            local.Applied.assign(st->Fields.size(), json());
                            local.Written.assign(st->Fields.size(), false);
                            local.PendingSince.assign(st->Fields.size(), 0.0);
                            auto& t = ent.GetComponent<TransformComponent>();
                            t.Translation = st->Position;
                            t.Rotation = st->Rotation;
                            t.Scale = st->Scale;
                        }
                        if (local.Hidden)
                        {
                            ent.SetActive(true); // back in this client's interest
                            local.Hidden = false;
                        }
                        auto& id = ent.GetComponent<NetworkIdentityComponent>();
                        id.NetId = netId;
                        id.Owner = st->Owner;
                        // The server keeps it across scene changes: so does this side.
                        if (st->Persistent && m_Manager && !m_Manager->IsDontDestroyOnLoadScene(ent.GetScene())) m_Manager->DontDestroyOnLoad(ent);
                        auto* nt = ent.TryGetComponent<NetworkTransformComponent>();
                        if (nt && nt->Mode == NetworkTransformComponent::SyncMode::Predict && st->Owner == m_LocalClient && m_LocalClient)
                        {
                            // Reconciliation: the server's position after the inputs it processed, then ours it has not.
                            while (!s.Pending.empty() && s.Pending.front().Seq <= lastInput) s.Pending.pop_front();
                            glm::vec3 p = st->Position;
                            for (const auto& input : s.Pending) p = Snap(Move(*nt, p, input.Move, float(tickDt)), s.Precision.x);
                            auto& t = ent.GetComponent<TransformComponent>();
                            const double error = glm::length(p - t.Translation);
                            if (error > 1e-3)
                            {
                                ++s.Stats.Corrections;
                                s.Stats.LastCorrection = error;
                            }
                            t.Translation = p;
                            t.Rotation = st->Rotation;
                            t.Scale = st->Scale;
                        }
                    }
                    for (auto it = s.Locals.begin(); it != s.Locals.end();)
                    {
                        if (applied.contains(it->first))
                        {
                            ++it;
                            continue;
                        }
                        Entity ent = it->second.Uuid ? Lookup(it->second.Uuid) : Entity();
                        if (ent && it->second.SceneObject && !s.Gone.contains(it->first))
                        {
                            // Out of interest: the scene's own entity waits, hidden, until it is relevant again.
                            if (!it->second.Hidden) ent.SetActive(false);
                            it->second.Hidden = true;
                            it->second.Samples.clear();
                            ++it;
                            continue;
                        }
                        if (ent) ent.GetScene()->DestroyEntityDeferred(ent);
                        s.Gone.erase(it->first);
                        it = s.Locals.erase(it);
                    }
                }
                else if (type == uint8_t(Msg::Rpc))
                {
                    Impl::QueuedRpc q;
                    q.NetId = uint32_t(in.VarU(32));
                    q.Flags = in.U8();
                    q.Name = in.String(64);
                    if (!in.Ok() || (q.Flags & ~(RpcGraph | RpcMulticast)) || !DecodeValue(in, q.Args) || !in.AtEnd() || !q.Args.is_array())
                    {
                        ++s.Stats.MalformedMessages;
                        continue;
                    }
                    q.Until = now + PendingRpcSeconds;
                    s.QueuedRpcs.push_back(std::move(q));
                    while (s.QueuedRpcs.size() > 256) s.QueuedRpcs.pop_front();
                }
                else ++s.Stats.MalformedMessages;
            }
        }
        // Server RPCs for entities this client has (an RPC may come before the snapshot that spawns its entity).
        for (auto it = s.QueuedRpcs.begin(); it != s.QueuedRpcs.end();)
        {
            Entity target = FindEntity(it->NetId);
            if (!target)
            {
                it = now > it->Until ? s.QueuedRpcs.erase(it) : std::next(it);
                continue;
            }
            std::string why;
            RpcTarget t;
            const ScriptRpc expected = it->Flags & RpcMulticast ? ScriptRpc::Multicast : ScriptRpc::Client;
            const bool resolved = Resolve(target, it->Name, it->Flags & RpcGraph, t, why);
            if (resolved)
            {
                // Entity arguments: wait (up to the RPC's second) for the spawned entities they name to be here.
                const auto kinds = RefKinds(t);
                json args = it->Args;
                bool unresolved = false;
                for (size_t i = 0; i < kinds.size() && i < args.size(); ++i)
                    if (kinds[i]) args[i] = RefIn(args[i], unresolved);
                if (unresolved && now <= it->Until)
                {
                    ++it;
                    continue;
                }
                it->Args = std::move(args);
            }
            if (resolved && (t.Kind == expected || (why = "not that kind of RPC", false)) && CheckArgs(t, it->Args, why))
            {
                ++s.Stats.RpcsReceived;
                if (!Run(t, it->Name, it->Args, 0, why)) Log(std::format("RPC {} failed: {}", it->Name, why));
            }
            else
            {
                ++s.Stats.RpcsRejected;
                Log(std::format("RPC {} from the server rejected: {}", it->Name, why));
            }
            it = s.QueuedRpcs.erase(it);
        }
        // Replicated fields: written once the script can take them (a just spawned entity's script may not run yet).
        for (const auto& [tickId, state] : s.Received)
        {
            if (tickId != s.AppliedTick) continue;
            for (const auto& [netId, st] : state)
            {
                auto local = s.Locals.find(netId);
                if (local == s.Locals.end() || !local->second.Uuid || !st->Names) continue;
                Entity ent = Lookup(local->second.Uuid);
                if (!ent) continue;
                auto& l = local->second;
                l.Applied.resize(st->Fields.size());
                l.Written.resize(st->Fields.size(), false);
                l.PendingSince.resize(st->Fields.size(), 0.0);
                for (size_t i = 0; i < st->Fields.size() && i < st->Names->size(); ++i)
                {
                    if (st->Fields[i].is_null()) continue;
                    // An entity reference by network id: this side's entity. One that is not here yet (it comes in a
                    // later snapshot) waits up to a second before it is written as null; it is written again when it
                    // comes (or goes).
                    const json* value = &st->Fields[i];
                    json local;
                    if (HasNetRef(*value))
                    {
                        bool unresolved = false;
                        local = RefIn(*value, unresolved);
                        value = &local;
                        if (unresolved && l.PendingSince[i] == 0.0) l.PendingSince[i] = now;
                        if (!unresolved) l.PendingSince[i] = 0.0;
                        else if (now - l.PendingSince[i] < PendingRefSeconds) continue;
                    }
                    if ((!l.Written[i] || l.Applied[i] != *value) && WriteField(ent, (*st->Names)[i], *value))
                    {
                        l.Applied[i] = *value;
                        l.Written[i] = true;
                    }
                }
            }
        }
        ClientScenePump(now);
        if (!s.Client->IsConnected()) return;
        // Prediction: the owned predicted entities move from this client's input at the server's tick rate.
        s.Accumulator = std::min(s.Accumulator + dt, tickDt * 5);
        std::vector<Entity> own;
        for (Scene* scene : Scenes())
        {
            auto& reg = scene->GetRegistry();
            for (auto ent : reg.view<NetworkIdentityComponent, NetworkTransformComponent>())
            {
                const auto& id = reg.get<NetworkIdentityComponent>(ent);
                if (id.NetId && id.Owner == m_LocalClient && m_LocalClient && reg.get<NetworkTransformComponent>(ent).Mode == NetworkTransformComponent::SyncMode::Predict)
                    own.push_back({ ent, scene });
            }
        }
        while (s.Accumulator >= tickDt - 1e-9)
        {
            s.Accumulator -= tickDt;
            s.SendTick = true;
            // (No input while it loads the server's scenes: the server would not take it.)
            if (own.empty() || !s.Welcomed || s.HaveGen != s.WantGen) continue;
            const auto& nt = own.front().GetComponent<NetworkTransformComponent>();
            glm::vec2 input = m_InputSource ? m_InputSource(own.front()) : Input::GetVector(nt.MoveAction.empty() ? m_Settings.MoveAction : nt.MoveAction);
            if (!std::isfinite(input.x) || !std::isfinite(input.y)) input = glm::vec2(0.0f);
            if (glm::length(input) > 1.0f) input = glm::normalize(input);
            // Both sides move with exactly the value the server will get.
            input = DequantizeInput(QuantizeInput(input).first, QuantizeInput(input).second);
            s.Pending.push_back({ ++s.InputSeq, input });
            while (s.Pending.size() > MaxPendingInputs) s.Pending.pop_front();
            for (auto& ent : own)
            {
                auto& t = ent.GetComponent<TransformComponent>();
                t.Translation = Snap(Move(ent.GetComponent<NetworkTransformComponent>(), t.Translation, input, float(tickDt)), s.Precision.x);
            }
        }
        // Interpolation: the others' entities as they were InterpolationDelay ago on the server.
        const double serverNow = now - s.ServerOffset;
        for (auto& [netId, local] : s.Locals)
        {
            if (!local.Uuid || local.Samples.empty()) continue;
            Entity ent = Lookup(local.Uuid);
            if (!ent) continue;
            auto* nt = ent.TryGetComponent<NetworkTransformComponent>();
            const auto& id = ent.GetComponent<NetworkIdentityComponent>();
            if (nt && nt->Mode == NetworkTransformComponent::SyncMode::Predict && id.Owner == m_LocalClient && m_LocalClient) continue;
            const double delay = nt ? nt->InterpolationDelay : 0.1;
            s.Stats.InterpolationDelay = delay;
            const double at = serverNow - delay;
            auto& t = ent.GetComponent<TransformComponent>();
            const auto& samples = local.Samples;
            if (at <= samples.front().Time || samples.size() == 1)
            {
                const auto& x = at <= samples.front().Time ? samples.front() : samples.back();
                t.Translation = x.Position;
                t.Rotation = x.Rotation;
                t.Scale = x.Scale;
                continue;
            }
            if (at >= samples.back().Time)
            {
                t.Translation = samples.back().Position;
                t.Rotation = samples.back().Rotation;
                t.Scale = samples.back().Scale;
                continue;
            }
            auto next = std::find_if(samples.begin(), samples.end(), [&](const Impl::Sample& x) { return x.Time > at; });
            const auto& b = *next;
            const auto& a = *std::prev(next);
            const float k = float((at - a.Time) / std::max(1e-9, b.Time - a.Time));
            t.Translation = glm::mix(a.Position, b.Position, k);
            t.Scale = glm::mix(a.Scale, b.Scale, k);
            t.Rotation = glm::eulerAngles(glm::slerp(glm::quat(a.Rotation), glm::quat(b.Rotation), k));
        }
    }

    void Session::AfterUpdate(float)
    {
        if (!m_Scene || m_Role == Role::None) return;
        ZM_PROFILE_SCOPE("Network");
        Impl& s = *m_Impl;
        const double now = Now();
        if (m_Role == Role::Client)
        {
            if (s.SendTick && s.Client->IsConnected())
            {
                s.SendTick = false;
                Writer w;
                w.U8(uint8_t(Msg::ClientTick));
                w.VarU(s.HaveGen);
                w.VarU(ViewStamp());
                w.VarU(s.Received.empty() ? 0 : s.Received.back().first);
                // The inputs the server has not acknowledged yet (consecutive: the first's number, then the values).
                const size_t count = std::min(s.Pending.size(), MaxInputsPerMessage);
                w.VarU(count);
                if (count) w.VarU(s.Pending[s.Pending.size() - count].Seq);
                for (size_t i = s.Pending.size() - count; i < s.Pending.size(); ++i)
                {
                    const auto [x, y] = QuantizeInput(s.Pending[i].Move);
                    w.U16(uint16_t(x));
                    w.U16(uint16_t(y));
                }
                s.Client->Send(w.Data(), false);
            }
            s.Client->Flush(now);
            s.Stats.NetworkedEntities = s.Locals.size();
            return;
        }
        if (!s.Ticked)
        {
            s.Server->Flush(now);
            return;
        }
        s.Ticked = false;
        const double start = Seconds();
        // The world as it is after this tick: every networked entity's state (unchanged ones keep their pointer).
        WorldState world;
        std::map<uint32_t, std::pair<glm::vec3, const NetworkIdentityComponent*>> where;
        for (auto it = s.Entities.begin(); it != s.Entities.end();)
        {
            Entity ent = Lookup(it->second);
            auto* id = ent ? ent.TryGetComponent<NetworkIdentityComponent>() : nullptr;
            if (!id || id->NetId != it->first)
            {
                if (auto cur = s.Current.find(it->first); cur != s.Current.end() && cur->second->SceneId) s.DestroyedSceneObjects.insert(cur->second->SceneId);
                it = s.Entities.erase(it);
                continue;
            }
            ++it;
        }
        // Entities that got a Network Identity some other way than Spawn: replicated when they came from a prefab.
        for (Scene* scene : Scenes())
        {
            auto& registry = scene->GetRegistry();
            for (auto ent : registry.view<NetworkIdentityComponent>())
            {
                auto& id = registry.get<NetworkIdentityComponent>(ent);
                if (id.NetId) continue;
                const UUID uuid = registry.get<IDComponent>(ent).ID;
                if (id.Prefab.empty() || !ValidPrefabPath(id.Prefab))
                {
                    if (s.Unreplicable.insert(uuid).second)
                        Log(std::format("'{}' has a Network Identity but was not spawned with Net::Spawn: not replicated", registry.get<TagComponent>(ent).Tag));
                    continue;
                }
                id.NetId = s.NextNetId++;
                s.Entities[id.NetId] = uuid;
            }
        }
        for (const auto& [netId, uuid] : s.Entities)
        {
            Entity ent = Lookup(uuid);
            const auto& id = ent.GetComponent<NetworkIdentityComponent>();
            const auto& t = ent.GetComponent<TransformComponent>();
            auto st = std::make_shared<EntityState>();
            st->NetId = netId;
            st->Owner = id.Owner;
            st->SceneId = id.SceneObject ? uint64_t(uuid) : 0;
            st->Prefab = id.SceneObject ? std::string() : id.Prefab;
            st->Position = t.Translation;
            st->Rotation = t.Rotation;
            st->Scale = t.Scale;
            // Quantized: what every client will have, exactly.
            if (s.Precision.x > 0) st->Position = DequantizeVec(st->QPosition = QuantizeVec(t.Translation, s.Precision.x), s.Precision.x);
            if (s.Precision.y > 0) st->Rotation = DequantizeVec(st->QRotation = QuantizeVec(t.Rotation, s.Precision.y), s.Precision.y);
            if (s.Precision.z > 0) st->Scale = DequantizeVec(st->QScale = QuantizeVec(t.Scale, s.Precision.z), s.Precision.z);
            st->Persistent = m_Manager && m_Manager->IsDontDestroyOnLoadScene(ent.GetScene());
            std::vector<uint8_t> refs;
            auto names = FieldNamesOf(ent, &st->Fields, &refs);
            for (size_t i = 0; i < refs.size() && i < st->Fields.size(); ++i)
                if (refs[i]) st->Fields[i] = RefOut(st->Fields[i], refs[i]);
            auto previous = s.Current.find(netId);
            if (previous != s.Current.end() && previous->second->Names && *previous->second->Names == names) st->Names = previous->second->Names;
            else st->Names = std::make_shared<const std::vector<std::string>>(std::move(names));
            world[netId] = previous != s.Current.end() && *previous->second == *st ? previous->second : StatePtr(st);
            where[netId] = { t.Translation, &id };
        }
        s.Current = world;
        s.Stats.NetworkedEntities = world.size();
        // Lag compensation: where every networked hitbox is at this tick (the snapshots' time).
        {
            Impl::RewindFrame frame;
            frame.Time = GetServerTime();
            frame.Poses.reserve(s.Rewind.empty() ? 16 : s.Rewind.back().Poses.size() + 8);
            for (Scene* scene : Scenes())
            {
                auto& reg = scene->GetRegistry();
                auto record = [&](auto view) {
                    for (auto ent : view)
                        if (const auto& id = reg.get<NetworkIdentityComponent>(ent); id.NetId)
                        {
                            const auto& t = reg.get<TransformComponent>(ent);
                            frame.Poses.push_back({ id.NetId, Pose{ t.Translation, t.Rotation, t.Scale } });
                        }
                };
                record(reg.view<NetworkIdentityComponent, CircleCollider2DComponent>());
                record(reg.view<NetworkIdentityComponent, BoxCollider2DComponent>());
                record(reg.view<NetworkIdentityComponent, SphereCollider3DComponent>());
                record(reg.view<NetworkIdentityComponent, BoxCollider3DComponent>());
                record(reg.view<NetworkIdentityComponent, CapsuleCollider3DComponent>());
            }
            std::sort(frame.Poses.begin(), frame.Poses.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            frame.Poses.erase(std::unique(frame.Poses.begin(), frame.Poses.end(), [](const auto& a, const auto& b) { return a.first == b.first; }), frame.Poses.end());
            s.Rewind.push_back(std::move(frame));
            while (!s.Rewind.empty() && s.Rewind.front().Time < s.Rewind.back().Time - m_Settings.RewindHistorySeconds - 1e-9) s.Rewind.pop_front();
            s.Stats.RewindFrames = s.Rewind.size();
        }
        std::map<uint32_t, glm::vec3> views; // client -> the position of its first entity (where is ordered by network id)
        for (const auto& [netId, info] : where)
            if (info.second->Owner) views.try_emplace(info.second->Owner, info.first);
        if (m_Settings.StateLogEvery && s.Tick % m_Settings.StateLogEvery == 0) ZM_CORE_INFO("{}", StateLine(s.Tick, world));
        size_t replicated = 0;
        for (auto& [client, r] : s.Clients)
        {
            // Nothing of these scenes before the client has them (and nothing while the server loads its own).
            if (!r.Connected || !r.Ready || !s.ServerReady) continue;
            const WorldState* baseline = nullptr;
            uint32_t baseTick = 0;
            if (r.HasAck)
                for (const auto& h : r.History)
                    if (h.first == r.AckedTick)
                    {
                        baseline = &h.second;
                        baseTick = h.first;
                    }
            // Interest: what is near the client's own entity (its first: the lowest network id), or everything while
            // it has none.
            auto view = views.find(client);
            const bool hasView = view != views.end();
            const glm::vec3 viewAt = hasView ? view->second : glm::vec3(0.0f);
            std::vector<uint32_t> relevant;
            for (const auto& [netId, info] : where)
            {
                const auto* id = info.second;
                bool keep = !hasView || id->AlwaysRelevant || id->Owner == client;
                if (!keep)
                {
                    float radius = id->RelevanceRadius > 0 ? id->RelevanceRadius : m_Settings.RelevanceRadius;
                    if (baseline && baseline->contains(netId)) radius *= 1.1f; // hysteresis: no flicker at the edge
                    keep = glm::length(info.first - viewAt) <= radius;
                }
                if (keep) relevant.push_back(netId);
            }
            WorldState record;
            std::vector<uint32_t> removed;
            if (baseline)
                for (const auto& [netId, st] : *baseline)
                {
                    if (std::binary_search(relevant.begin(), relevant.end(), netId)) record[netId] = st;
                    else removed.push_back(netId);
                }
            // The owned entities first, then the rest round-robin from where the last snapshot stopped.
            std::vector<uint32_t> order;
            for (uint32_t netId : relevant)
                if (where[netId].second->Owner == client) order.push_back(netId);
            const size_t n = relevant.size();
            for (size_t i = 0; i < n; ++i)
            {
                const uint32_t netId = relevant[(r.Rotate + i) % n];
                if (where[netId].second->Owner != client) order.push_back(netId);
            }
            Writer entries;
            size_t count = 0, examined = 0;
            bool full = false;
            for (uint32_t netId : order)
            {
                ++examined;
                const StatePtr& cur = world[netId];
                const EntityState* base = nullptr;
                if (baseline)
                    if (auto b = baseline->find(netId); b != baseline->end()) base = b->second.get();
                if (base == cur.get()) continue;
                Writer w;
                w.VarU(netId);
                uint8_t flags = 0;
                if (!base) flags = 32 | 16 | 1 | 2 | 4 | (cur->Fields.empty() ? 0 : 8) | (cur->Persistent ? 64 : 0);
                else
                {
                    if (base->Owner != cur->Owner) flags |= 16;
                    if (base->Persistent != cur->Persistent) flags |= 64;
                    if (base->Position != cur->Position) flags |= 1;
                    if (base->Rotation != cur->Rotation) flags |= 2;
                    if (base->Scale != cur->Scale) flags |= 4;
                    if (base->Fields != cur->Fields) flags |= 8;
                    if (base->SceneId != cur->SceneId || base->Prefab != cur->Prefab || base->Fields.size() != cur->Fields.size()) flags = 32 | 16 | 1 | 2 | 4 | 8 | (cur->Persistent ? 64 : 0);
                }
                w.U8(flags);
                if (flags & 32)
                {
                    if (cur->SceneId)
                    {
                        w.U8(0);
                        w.U64(cur->SceneId);
                    }
                    else
                    {
                        w.U8(1);
                        w.String(cur->Prefab);
                    }
                    w.VarU(cur->Names->size());
                    for (const auto& name : *cur->Names) w.String(name);
                }
                if (flags & 16) w.VarU(cur->Owner);
                if (flags & 64) w.U8(cur->Persistent ? 1 : 0);
                // Floats, or the steps' change from the client's baseline (zig-zag varints; absolute when it is new).
                auto part = [&](float step, const glm::vec3& value, const glm::i64vec3& steps, const glm::i64vec3* from) {
                    if (step <= 0)
                    {
                        w.F32(value.x);
                        w.F32(value.y);
                        w.F32(value.z);
                        return;
                    }
                    for (int axis = 0; axis < 3; ++axis) w.VarI(steps[axis] - (from ? (*from)[axis] : 0));
                };
                const bool fresh = (flags & 32) || !base;
                if (flags & 1) part(s.Precision.x, cur->Position, cur->QPosition, fresh ? nullptr : &base->QPosition);
                if (flags & 2) part(s.Precision.y, cur->Rotation, cur->QRotation, fresh ? nullptr : &base->QRotation);
                if (flags & 4) part(s.Precision.z, cur->Scale, cur->QScale, fresh ? nullptr : &base->QScale);
                if (flags & 8)
                {
                    Writer f;
                    size_t changed = 0;
                    for (size_t i = 0; i < cur->Fields.size(); ++i)
                        if ((flags & 32) || !base || i >= base->Fields.size() || base->Fields[i] != cur->Fields[i])
                        {
                            Writer one;
                            one.VarU(i);
                            if (!EncodeValue(one, cur->Fields[i], nullptr, FieldLimits)) continue; // (too big: not sent)
                            f.Bytes(one.Data().data(), one.Size());
                            ++changed;
                        }
                    w.VarU(changed);
                    w.Bytes(f.Data().data(), f.Size());
                }
                if (count > 0 && entries.Size() + w.Size() > m_Settings.SnapshotBudget)
                {
                    full = true;
                    break;
                }
                entries.Bytes(w.Data().data(), w.Size());
                ++count;
                record[netId] = cur;
            }
            if (n) r.Rotate = full ? (r.Rotate + examined) % n : 0;
            Writer msg;
            msg.U8(uint8_t(Msg::Snapshot));
            msg.VarU(s.Generation);
            msg.VarU(s.Tick);
            msg.VarU(baseTick);
            msg.VarU(r.LastInput);
            msg.VarU(removed.size());
            for (uint32_t netId : removed) msg.VarU((uint64_t(netId) << 1) | (world.contains(netId) ? 0u : 1u));
            msg.VarU(count);
            msg.Bytes(entries.Data().data(), entries.Size());
            if (s.Server->Send(client, msg.Data(), false))
            {
                ++s.Stats.SnapshotsSent;
                s.Stats.SnapshotBytes += msg.Size();
            }
            replicated += count;
            r.Relevant = record.size();
            r.History.push_back({ s.Tick, std::move(record) });
            while (r.History.size() > HistorySize) r.History.pop_front();
            if (r.HasAck && (r.History.front().first > r.AckedTick)) r.HasAck = false; // the baseline fell out: full again
        }
        s.Server->Flush(now);
        s.Stats.ReplicatedEntities = replicated;
        s.TickWork += Seconds() - start;
        const double ms = s.TickWork * 1000.0;
        s.TickWork = 0;
        ++s.TickCount;
        s.Stats.TickMs = ms;
        s.Stats.MaxTickMs = std::max(s.Stats.MaxTickMs, ms);
        s.Stats.AverageTickMs += (ms - s.Stats.AverageTickMs) / double(std::min<uint64_t>(s.TickCount, 100));
        (void)now;
    }

    // ===================================================================== monitoring
    SessionStats Session::GetStats() const
    {
        SessionStats st = m_Impl->Stats;
        if (m_Role == Role::Server) st.Tick = m_Impl->Tick;
        st.RemovalRecords = m_Impl->Gone.size();
        return st;
    }

    std::vector<SessionClient> Session::GetClients() const
    {
        std::vector<SessionClient> out;
        if (!m_Impl->Server) return out;
        for (const auto& [id, r] : m_Impl->Clients)
        {
            SessionClient c;
            c.Id = id;
            c.Connected = r.Connected && m_Impl->Server->HasClient(id);
            if (const auto* conn = m_Impl->Server->GetConnection(id)) c.Stats = conn->GetStats();
            for (const auto& info : m_Impl->Server->GetClients())
                if (info.Id == id) c.Peer = info.Peer;
            c.Relevant = r.Relevant;
            c.AckedTick = r.AckedTick;
            c.RpcsRejected = r.RpcsRejected;
            c.InputsRejected = r.InputsRejected;
            c.Ready = r.Ready;
            c.ReadyGeneration = r.ReadyGen;
            c.LoadMs = r.LoadMs;
            out.push_back(c);
        }
        return out;
    }

    json Session::DescribeEntities() const
    {
        json out = json::array();
        if (!m_Scene) return out;
        std::vector<std::pair<uint32_t, Entity>> list;
        for (Scene* scene : Scenes())
            for (auto e : scene->GetRegistry().view<NetworkIdentityComponent>())
                if (scene->GetRegistry().get<NetworkIdentityComponent>(e).NetId) list.push_back({ scene->GetRegistry().get<NetworkIdentityComponent>(e).NetId, Entity{ e, scene } });
        std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [netId, ent] : list)
        {
            const auto& t = ent.GetComponent<TransformComponent>();
            FieldValues values;
            const auto names = FieldNamesOf(ent, &values);
            json fields = json::object();
            for (size_t i = 0; i < names.size(); ++i) fields[names[i]] = values[i];
            out.push_back({ { "NetId", netId }, { "Owner", ent.GetComponent<NetworkIdentityComponent>().Owner }, { "Name", ent.GetName() },
                            { "Position", { t.Translation.x, t.Translation.y, t.Translation.z } }, { "Fields", std::move(fields) } });
        }
        return out;
    }

    const Connection* Session::GetServerConnection() const { return m_Impl->Client ? m_Impl->Client->GetConnection() : nullptr; }

}
