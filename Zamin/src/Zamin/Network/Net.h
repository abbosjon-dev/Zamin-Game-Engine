#pragma once

/// @file
/// @brief Networking for C++ scripts (docs/Networking.md): the role of this process, ownership, RPC calls and
/// networked spawns. Without a network session a game is its own server (IsServer true, RPCs run at once).
///
/// @code
///   ZM_REGISTER_SCRIPT(Player, ZM_REPLICATED(Player, Score),
///       ZM_SERVER_RPC(Player, Collect, "Coin"), ZM_MULTICAST_RPC(Player, Sparkle, "At").Unreliable())
///   void OnUpdate(Timestep) override
///   {
///       if (Net::IsOwner(*this) && Input::IsActionJustPressed("Collect")) Net::CallRpc(*this, "Collect", coin);
///   }
///   void Collect(EntityRef coin) { if (Net::IsServer(*this)) { ++Score; Net::CallRpc(*this, "Sparkle", at); } }
/// @endcode

#include "Zamin/Core/Log.h"
#include "Zamin/Network/NetSession.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scripting/ScriptableEntity.h"

#include <string>
#include <type_traits>

namespace Zamin::Net {

    inline Session* SessionOf(const ScriptableEntity& self) { return Session::Of(self.GetScene()); }
    inline bool IsServer(const ScriptableEntity& self) { return IsServer(self.GetScene()); }
    inline bool IsClient(const ScriptableEntity& self) { return IsClient(self.GetScene()); }
    /// This side's own entity (a client's; on the server the ones the server owns).
    inline bool IsOwner(const ScriptableEntity& self) { return IsOwner(self.GetEntity()); }
    /// The local player's client id (0: the host, a server, no session).
    inline uint32_t LocalClient(const ScriptableEntity& self)
    {
        auto* s = SessionOf(self);
        return s ? s->GetLocalClient() : 0;
    }
    /// The owner of the script's entity (0: the server).
    inline uint32_t OwnerOf(const ScriptableEntity& self)
    {
        auto* id = self.GetEntity().TryGetComponent<NetworkIdentityComponent>();
        return id ? id->Owner : 0;
    }

    /// Calls an RPC of this script's class (ZM_SERVER_RPC / ZM_CLIENT_RPC / ZM_MULTICAST_RPC) with typed arguments;
    /// false (logged) when it cannot be called from here or the arguments do not fit.
    template<typename... Args>
    bool CallRpc(ScriptableEntity& self, const std::string& method, const Args&... args)
    {
        nlohmann::json list = nlohmann::json::array();
        (list.push_back(ScriptReflection::Marshal<std::remove_cvref_t<Args>>::To(args)), ...);
        std::string error;
        if (Call(self.GetEntity(), method, list, false, &error)) return true;
        ZM_CORE_WARN("RPC {}: {}", method, error);
        return false;
    }

    /// Server: spawns a networked prefab (owner 0: the server's); without a session a plain Instantiate. Invalid on
    /// a client.
    inline Entity Spawn(ScriptableEntity& self, const std::string& prefab, const glm::vec3& position, uint32_t owner = 0)
    {
        if (auto* s = SessionOf(self)) return s->Spawn(prefab, position, owner);
        return self.Instantiate(prefab, position);
    }
    /// Server: loads a scene on every side (the clients follow: Session::LoadScene); without a session a plain
    /// LoadScene. False (logged) on a client or when it cannot be loaded.
    inline bool LoadScene(ScriptableEntity& self, const std::string& path, LoadSceneMode mode = LoadSceneMode::Single)
    {
        auto* s = SessionOf(self);
        if (!s)
        {
            self.LoadScene(path, mode);
            return true;
        }
        std::string error;
        if (s->LoadScene(path, mode, &error)) return true;
        ZM_CORE_WARN("Net::LoadScene {}: {}", path, error);
        return false;
    }

    /// Server (in a server RPC: lag compensation): a raycast against the networked hitboxes as the RPC's client saw
    /// them (rewound to its view, at most MaxRewindSeconds back), this script's entity left out; without a session (or
    /// on the host's own call) as they are now. A client gets no hit.
    inline RewoundHit RewoundRaycast(ScriptableEntity& self, const glm::vec3& origin, const glm::vec3& direction, float maxDistance)
    {
        Session* s = SessionOf(self);
        if (s) return s->RewoundRaycast(RpcSender(), origin, direction, maxDistance, self.GetEntity());
        RewoundHit hit; // (no session: the hitboxes now)
        float best = maxDistance;
        Scene& scene = self.GetScene();
        for (auto e : scene.GetRegistry().view<NetworkIdentityComponent>())
            if (Entity ent{ e, &scene }; ent != self.GetEntity() && HasHitbox(ent))
            {
                const auto& t = ent.GetComponent<TransformComponent>();
                const Hitbox box = HitboxOf(ent, Pose{ t.Translation, t.Rotation, t.Scale });
                if (float d = 0; Raycast(box, origin, direction, best, d))
                {
                    hit.Hit = true;
                    hit.Target = ent;
                    hit.Distance = best = d;
                    hit.Point = origin + glm::normalize(box.Is2D() ? glm::vec3(glm::vec2(direction), 0.0f) : direction) * d;
                }
            }
        return hit;
    }

    /// Server: destroys a networked entity on every side; without a session a plain Destroy.
    inline void Despawn(ScriptableEntity& self, Entity entity)
    {
        auto* s = SessionOf(self);
        if (!s) self.Destroy(entity);
        else if (s->IsServer()) s->Despawn(entity);
    }

}
