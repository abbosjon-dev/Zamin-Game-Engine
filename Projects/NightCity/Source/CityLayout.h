#pragma once

// Night City's layout: a dense grid of city blocks (towers around closed courtyards with props in them), street lamps
// (point lights) along every street and neon spots on the towers, and the camera's fly-through along the streets with
// sharp turns at the crossings. Header-only: the game builds it at start (CityDirector), and the engine's render tests
// and ZaminBench --large-scene build the very same city (Tests/RenderTests.cpp, Tests/LargeSceneBench.cpp).

#include <Zamin/Zamin.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace NightCity {

    struct CityOptions
    {
        int Blocks = 16;          // blocks per side
        float BlockSize = 18.0f;  // a block's side (metres)
        float Street = 8.0f;      // street width
        float LampSpacing = 9.0f; // metres between lamps along a street (each side of the street, staggered)
        int MaxLights = 2048;     // point + spot lights at most
        int PropsPerCourtyard = 6;
        uint32_t Seed = 7;
        bool Shadows = false;     // the lamps and neon spots cast shadows (the renderer's budget picks the closest each frame)
    };

    struct CityStats
    {
        uint32_t Buildings = 0, Props = 0, PointLights = 0, SpotLights = 0;
    };

    // A small deterministic random generator (the same city on every machine and compiler).
    struct CityRandom
    {
        uint32_t State;
        explicit CityRandom(uint32_t seed) : State(seed * 2654435761u + 12345u) {}
        uint32_t Next()
        {
            State ^= State << 13;
            State ^= State >> 17;
            State ^= State << 5;
            return State;
        }
        float Unit() { return float(Next() & 0xffffff) / float(0x1000000); }
        float Range(float a, float b) { return a + (b - a) * Unit(); }
    };

    inline float CityPitch(const CityOptions& o) { return o.BlockSize + o.Street; }
    // The centre of the street before block `i` (along one axis), the city centred on the origin.
    inline float StreetCenter(const CityOptions& o, int i) { return (float(i) - float(o.Blocks) * 0.5f) * CityPitch(o) - o.Street * 0.5f; }

    // The scene's night look: a dark sky, a faint moon (the shadowed sun), little ambient light.
    inline void ApplyNightSettings(Zamin::Scene& scene)
    {
        auto& s = scene.GetSettings();
        s.SkyTopColor = { 0.02f, 0.03f, 0.07f };
        s.SkyHorizonColor = { 0.10f, 0.08f, 0.12f };
        s.GroundColor = { 0.03f, 0.03f, 0.03f };
        s.AmbientIntensity = 0.3f;
        s.Sky.SunDisc = false;
        s.ShadowDistance = 60.0f;
    }

    inline Zamin::Entity AddBox(Zamin::Scene& scene, const std::string& name, Zamin::PrimitiveMesh type, const glm::vec3& position,
                                const glm::vec3& scale, const glm::vec4& albedo, float roughness = 0.7f, const glm::vec3& emission = glm::vec3(0.0f))
    {
        Zamin::Entity e = scene.CreateEntity(name);
        auto& t = e.GetTransform();
        t.Translation = position;
        t.Scale = scale;
        auto& mr = e.AddComponent<Zamin::MeshRendererComponent>();
        mr.Type = type;
        mr.Mat.Albedo = albedo;
        mr.Mat.Roughness = roughness;
        if (emission != glm::vec3(0.0f))
        {
            mr.Mat.Emission = emission;
            mr.Mat.EmissionStrength = 1.0f;
        }
        Zamin::Scene::ResolveMeshRenderer(mr);
        return e;
    }

    // Builds the city into `scene` (its night settings, the moon, the ground, the blocks and the lights).
    inline CityStats BuildCity(Zamin::Scene& scene, const CityOptions& o = {})
    {
        using namespace Zamin;
        CityStats stats;
        CityRandom rng(o.Seed);
        ApplyNightSettings(scene);
        {
            Entity moon = scene.CreateEntity("Moon");
            moon.GetTransform().Rotation = { glm::radians(-50.0f), glm::radians(30.0f), 0.0f };
            auto& l = moon.AddComponent<DirectionalLightComponent>();
            l.Color = { 0.55f, 0.65f, 1.0f };
            l.Intensity = 0.6f;
            l.CastShadows = true;
        }
        const float pitch = CityPitch(o), extent = float(o.Blocks) * pitch;
        AddBox(scene, "Ground", PrimitiveMesh::Plane, { -o.Street * 0.5f, 0.0f, -o.Street * 0.5f }, { extent + o.Street, 1.0f, extent + o.Street },
               { 0.35f, 0.34f, 0.33f, 1.0f }, 0.85f);

        // A few shared looks: equal materials are drawn as instances.
        const glm::vec4 facades[] = { { 0.42f, 0.40f, 0.38f, 1 }, { 0.30f, 0.33f, 0.38f, 1 }, { 0.55f, 0.50f, 0.44f, 1 }, { 0.25f, 0.24f, 0.26f, 1 } };
        const glm::vec4 props[] = { { 0.6f, 0.3f, 0.1f, 1 }, { 0.2f, 0.5f, 0.3f, 1 }, { 0.7f, 0.7f, 0.2f, 1 } };
        const glm::vec3 neon[] = { { 1.0f, 0.15f, 0.6f }, { 0.1f, 0.8f, 1.0f }, { 0.5f, 1.0f, 0.2f }, { 1.0f, 0.6f, 0.1f } };
        int lights = 0;
        for (int bz = 0; bz < o.Blocks; bz++)
            for (int bx = 0; bx < o.Blocks; bx++)
            {
                // The block: four towers on its corners and walls between them close the courtyard.
                const glm::vec2 origin((float(bx) - float(o.Blocks) * 0.5f) * pitch, (float(bz) - float(o.Blocks) * 0.5f) * pitch);
                const float half = o.BlockSize * 0.5f, tower = o.BlockSize * 0.42f;
                for (int corner = 0; corner < 4; corner++)
                {
                    const float height = rng.Range(8.0f, 42.0f);
                    const glm::vec2 c = origin + glm::vec2(corner & 1 ? o.BlockSize - tower * 0.5f : tower * 0.5f, corner & 2 ? o.BlockSize - tower * 0.5f : tower * 0.5f);
                    AddBox(scene, "Tower", PrimitiveMesh::Cube, { c.x, height * 0.5f, c.y }, { tower, height, tower }, facades[rng.Next() % 4]);
                    stats.Buildings++;
                    // Neon: a spot light on some towers, shining down the facade.
                    if (lights < o.MaxLights && rng.Unit() < 0.35f)
                    {
                        Entity spot = scene.CreateEntity("Neon");
                        spot.GetTransform().Translation = { c.x + (corner & 1 ? tower * 0.5f + 0.6f : -tower * 0.5f - 0.6f), rng.Range(4.0f, 9.0f), c.y };
                        spot.GetTransform().Rotation = { glm::radians(-90.0f), 0.0f, 0.0f };
                        auto& l = spot.AddComponent<SpotLightComponent>();
                        l.Color = neon[rng.Next() % 4];
                        l.Intensity = 120.0f;
                        l.Range = 11.0f;
                        l.InnerAngle = 18.0f;
                        l.OuterAngle = 35.0f;
                        l.CastShadows = o.Shadows;
                        l.StaticShadow = true; // (it never moves: its tile is drawn once)
                        stats.SpotLights++;
                        lights++;
                    }
                }
                const float wallHeight = rng.Range(6.0f, 14.0f), wall = o.BlockSize - 2.0f * tower + 0.2f;
                AddBox(scene, "Wall", PrimitiveMesh::Cube, { origin.x + half, wallHeight * 0.5f, origin.y + 1.0f }, { wall, wallHeight, 2.0f }, facades[3]);
                AddBox(scene, "Wall", PrimitiveMesh::Cube, { origin.x + half, wallHeight * 0.5f, origin.y + o.BlockSize - 1.0f }, { wall, wallHeight, 2.0f }, facades[3]);
                AddBox(scene, "Wall", PrimitiveMesh::Cube, { origin.x + 1.0f, wallHeight * 0.5f, origin.y + half }, { 2.0f, wallHeight, wall }, facades[3]);
                AddBox(scene, "Wall", PrimitiveMesh::Cube, { origin.x + o.BlockSize - 1.0f, wallHeight * 0.5f, origin.y + half }, { 2.0f, wallHeight, wall },
                       facades[3]);
                stats.Buildings += 4;
                // The courtyard's props: hidden from the streets by the towers and walls.
                for (int p = 0; p < o.PropsPerCourtyard; p++)
                {
                    const glm::vec3 at(origin.x + half + rng.Range(-wall * 0.4f, wall * 0.4f), 0.0f, origin.y + half + rng.Range(-wall * 0.4f, wall * 0.4f));
                    const bool round = rng.Unit() < 0.5f;
                    const float size = rng.Range(0.6f, 1.6f);
                    AddBox(scene, "Prop", round ? PrimitiveMesh::Sphere : PrimitiveMesh::Cube, at + glm::vec3(0.0f, size * 0.5f, 0.0f), glm::vec3(size), props[rng.Next() % 3]);
                    stats.Props++;
                }
            }
        // Street lamps on both sides of every street, staggered (warm and cold ones).
        for (int axis = 0; axis < 2 && lights < o.MaxLights; axis++)
            for (int street = 0; street <= o.Blocks && lights < o.MaxLights; street++)
            {
                const float center = StreetCenter(o, street);
                for (float along = -extent * 0.5f; along < extent * 0.5f && lights < o.MaxLights; along += o.LampSpacing)
                {
                    const float side = (int(std::floor(along / o.LampSpacing)) & 1) ? 1.0f : -1.0f;
                    const float across = center + side * (o.Street * 0.5f - 0.6f);
                    Entity lamp = scene.CreateEntity("Lamp");
                    lamp.GetTransform().Translation = axis == 0 ? glm::vec3(along, 4.5f, across) : glm::vec3(across, 4.5f, along);
                    auto& l = lamp.AddComponent<PointLightComponent>();
                    const bool warm = rng.Unit() < 0.7f;
                    l.Color = warm ? glm::vec3(1.0f, 0.72f, 0.4f) : glm::vec3(0.6f, 0.75f, 1.0f);
                    l.Intensity = rng.Range(30.0f, 45.0f);
                    l.Radius = rng.Range(12.0f, 16.0f);
                    l.CastShadows = o.Shadows;
                    l.StaticShadow = true; // (only its brightness flickers: the shadow stays)
                    stats.PointLights++;
                    lights++;
                }
            }
        return stats;
    }

    // The fly-through: along one street, a sharp turn onto the crossing one every few blocks, at lamp height and fast
    // (`speed` metres a second) - new streets open up all the time behind the corners. Position and the direction looked in.
    struct CityCameraPose
    {
        glm::vec3 Position{ 0.0f };
        float Yaw = 0.0f; // radians around Y, 0 looks along -Z
        float Pitch = 0.0f;
    };

    inline CityCameraPose CityCameraAt(const CityOptions& o, float seconds, float speed = 20.0f)
    {
        // Legs of four blocks, +X then -Z, from one corner of the city towards the opposite one; then it starts over.
        const float leg = 4.0f * CityPitch(o);
        const int pairs = std::max(1, (o.Blocks - 2) / 4);
        const float d = std::fmod(std::max(seconds * speed, 0.0f), 2.0f * float(pairs) * leg);
        const int k = int(d / leg);
        const float within = d - float(k) * leg;
        CityCameraPose pose;
        pose.Position = { StreetCenter(o, 1) + float((k + 1) / 2) * leg, 3.2f, StreetCenter(o, o.Blocks - 1) - float(k / 2) * leg };
        if (k % 2 == 0)
        {
            pose.Position.x += within;
            pose.Yaw = glm::radians(-90.0f); // along +X
        }
        else
        {
            pose.Position.z -= within;
            pose.Yaw = 0.0f; // along -Z
        }
        pose.Pitch = glm::radians(-4.0f);
        return pose;
    }

}
