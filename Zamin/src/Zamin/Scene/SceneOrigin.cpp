// Scene::ShiftOrigin: the floating origin's move of everything in a scene (docs/Terrain.md#floating-origin).
#include "Zamin/Scene/Scene.h"
#include "Zamin/Physics/PhysicsWorld2D.h"
#include "Zamin/Physics/PhysicsWorld3D.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scene/Entity.h"
#include "Zamin/Scene/ParticleSystem.h"

namespace Zamin {
    Scene::OriginShiftStats Scene::ShiftOrigin(const glm::vec3& delta)
    {
        OriginShiftStats stats;
        if (delta == glm::vec3(0) || !std::isfinite(delta.x) || !std::isfinite(delta.y) || !std::isfinite(delta.z)) return stats;
        // Root entities (a child moves with its parent); screen-space UI does not live in the world.
        for (auto handle : m_Registry.view<TransformComponent>())
        {
            Entity entity(handle, this);
            if (GetParent(entity) || entity.HasComponent<UICanvasComponent>() || entity.HasComponent<UITransformComponent>()) continue;
            entity.GetComponent<TransformComponent>().Translation -= delta;
            ++stats.Roots;
        }
        InvalidateWorldTransforms();
        if (m_PhysicsWorld3D) stats.Bodies3D = m_PhysicsWorld3D->ShiftOrigin(delta);
        if (m_PhysicsWorld)
        {
            m_PhysicsWorld->ShiftOrigin(glm::vec2(delta));
            stats.Bodies2D = m_PhysicsWorld->GetBodyCount();
        }
        // World-space particles (Local ones move with their emitter, Custom ones with their space's entity).
        for (auto handle : m_Registry.view<ParticleSystemComponent>())
        {
            auto& ps = m_Registry.get<ParticleSystemComponent>(handle);
            if (ps.Space != ParticleSystemComponent::SimulationSpace::World) continue;
            for (auto& particle : ps.Particles) particle.Position -= delta;
            for (auto& point : ps.TrailPool.Points) point.Position -= delta;
            stats.Particles += ps.Particles.size();
        }
        // Doppler: the velocity measured from the last position must not see the jump.
        for (auto handle : m_Registry.view<AudioSourceComponent>())
            m_Registry.get<AudioSourceComponent>(handle).LastPosition -= delta;
        for (auto handle : m_Registry.view<AudioListenerComponent>())
            m_Registry.get<AudioListenerComponent>(handle).LastPosition -= delta;
        // Navigation: the runtime grids are in world space (2D: XY, 3D: XZ with floor heights).
        for (auto handle : m_Registry.view<NavGrid2DComponent>())
        {
            auto& grid = m_Registry.get<NavGrid2DComponent>(handle).Grid;
            if (grid.IsEmpty()) continue;
            grid.Translate(-glm::vec2(delta.x, delta.y), 0.0f);
            ++stats.NavGrids;
        }
        for (auto handle : m_Registry.view<NavGrid3DComponent>())
        {
            auto& grid = m_Registry.get<NavGrid3DComponent>(handle).Grid;
            if (grid.IsEmpty()) continue;
            grid.Translate(-glm::vec2(delta.x, delta.z), -delta.y);
            ++stats.NavGrids;
        }
        for (auto handle : m_Registry.view<NavAgentComponent>())
        {
            auto& agent = m_Registry.get<NavAgentComponent>(handle);
            agent.Destination -= delta;
            for (auto& corner : agent.Path) corner -= delta;
            agent.TraversalEntry -= delta;
            agent.TraversalExit -= delta;
            agent.FeelerOrigin -= delta;
            for (auto& end : agent.FeelerEnds) end -= delta;
            ++stats.Agents;
        }
        for (auto handle : m_Registry.view<NavObstacleComponent>())
        {
            auto& obstacle = m_Registry.get<NavObstacleComponent>(handle);
            for (auto& p : obstacle.CarvedPoints) p -= delta;
            for (auto& p : obstacle.LastPoints) p -= delta;
        }
        for (auto handle : m_Registry.view<PatrolPathComponent>())
        {
            auto& patrol = m_Registry.get<PatrolPathComponent>(handle);
            if (patrol.Source == PatrolPathComponent::PointSource::Points && !patrol.RelativeToStart)
                for (auto& point : patrol.Points) point.Position -= delta;
            patrol.StartPosition -= delta;
            patrol.Target -= delta;
            patrol.IssuedTarget -= delta;
        }
        for (auto handle : m_Registry.view<Camera2DFollowComponent>())
        {
            auto& follow = m_Registry.get<Camera2DFollowComponent>(handle);
            const glm::vec2 planar(delta);
            follow.LastTarget -= planar;
            follow.BoundsMin -= planar;
            follow.BoundsMax -= planar;
        }
        return stats;
    }
}
