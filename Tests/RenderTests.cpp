// Zamin rendering regression test: draws reference scenes offscreen (a fixed size, a fixed camera,
// nothing updated) and compares each picture with the stored one in Tests/Reference/<name>.png.
// Needs a GL context, so a display (xvfb in CI) - the unit tests (ZaminTests) stay GL-free.
//
//   ZaminRenderTests [--update] [--filter <text>] [--list] [--out <dir>] [--reference <dir>]
//                    [--threshold <0..255>] [--max-percent <p>] [--save-all]
//
//   --update        writes the pictures as the new references (after an intended change of the look)
//   --filter        only the cases whose name contains the text
//   --threshold     a pixel differs when one colour channel differs by more than this (default 8)
//   --max-percent   a case fails when more than this share of its pixels differ (default 0.5)
//   --save-all      writes the pictures of the cases that matched too (not only of the failed ones)
// On a failure <out>/<name>.png (the new picture), <name>.diff.png (red: what differs) and
// <name>.compare.png (reference | new | difference side by side) are written. Every run writes
// <out>/report.json (each case's numbers, the GL renderer) and <out>/summary.md (a Markdown table: CI
// shows it on the run's page). Exit code 0: every case matched.
#include <Zamin/Zamin.h>
#include <Zamin/Scene/Foliage.h>
#include <Zamin/Renderer/LightClusters.h>

#include "CityLayout.h" // Projects/NightCity/Source: the stress sample's city

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <string>
#include <vector>

#ifndef ZAMIN_SOURCE_DIR
#define ZAMIN_SOURCE_DIR "."
#endif
#ifndef ZAMIN_RENDER_TEST_OUTPUT
#define ZAMIN_RENDER_TEST_OUTPUT "RenderTests"
#endif

namespace fs = std::filesystem;
using namespace Zamin;

namespace {

    constexpr uint32_t s_Width = 480, s_Height = 270;

    // One picture to check.
    struct RenderCase
    {
        std::string Name;
        std::string Description;               // what it covers (printed with --list)
        std::function<Ref<Scene>()> Build;
        EditorCameraState Camera;
        std::string Reference;                 // another case's reference it must match (empty: its own)
        SceneRenderOptions Options;
        bool NoCullingOrInstancing = false;    // drawn without frustum culling and GPU instancing
        bool FoliageLODDebug = false;          // Renderer3D's foliage LOD/HLOD debug colours
        // The editor's selection outline over the picture: these entities (by name, with their
        // children; the last one is the primary selection) and the one under the mouse.
        std::vector<std::string> Outline;
        std::string OutlineHover;
        // Temporal AA: the frame is drawn Frames times through one view (its history), Animate moving the scene before
        // each; the last picture is compared.
        int Frames = 1;
        bool TemporalAA = false;
        std::function<void(Scene&, int)> Animate;
        std::function<EditorCameraState(int)> CameraPath; // the camera of each frame (instead of Camera)
        bool NoOcclusion = false;              // occlusion culling off
        bool MaterialWarmUp = false;           // Renderer3D::RequestMaterialWarmUp before the first frame
        bool ReadbackOcclusion = false;        // occlusion culling's readback path (the GPU test off)
        glm::uvec3 ClusterGrid{ 0 };           // the light clusters' tiles x tiles x slices (0: the renderer's default)
        // A check of its own besides the reference (an error text, empty when it passed); it may draw variants.
        std::function<std::string(const RenderCase&, const std::vector<uint8_t>&)> Check;
    };

    // ------------------------------------------------------------------ scene building helpers
    Entity AddMesh(const Ref<Scene>& scene, const std::string& name, PrimitiveMesh type, const glm::vec3& position,
                   const glm::vec3& scale, const glm::vec4& albedo, float metallic = 0.0f, float roughness = 0.5f,
                   const glm::vec3& rotation = glm::vec3(0.0f))
    {
        Entity e = scene->CreateEntity(name);
        auto& t = e.GetTransform();
        t.Translation = position;
        t.Rotation = rotation;
        t.Scale = scale;
        auto& mr = e.AddComponent<MeshRendererComponent>();
        mr.Type = type;
        mr.Mat.Albedo = albedo;
        mr.Mat.Metallic = metallic;
        mr.Mat.Roughness = roughness;
        Scene::ResolveMeshRenderer(mr);
        return e;
    }

    Entity AddSun(const Ref<Scene>& scene, const std::string& name, const glm::vec3& rotation, const glm::vec3& color, float intensity,
                  bool shadows)
    {
        Entity e = scene->CreateEntity(name);
        e.GetTransform().Rotation = rotation;
        auto& l = e.AddComponent<DirectionalLightComponent>();
        l.Color = color;
        l.Intensity = intensity;
        l.CastShadows = shadows;
        return e;
    }

    Entity AddPointLight(const Ref<Scene>& scene, const glm::vec3& position, const glm::vec3& color, float intensity, float radius)
    {
        Entity e = scene->CreateEntity("Point");
        e.GetTransform().Translation = position;
        auto& l = e.AddComponent<PointLightComponent>();
        l.Color = color;
        l.Intensity = intensity;
        l.Radius = radius;
        return e;
    }

    Entity AddSpotLight(const Ref<Scene>& scene, const glm::vec3& position, const glm::vec3& rotation, const glm::vec3& color,
                        float intensity, float range, float inner, float outer)
    {
        Entity e = scene->CreateEntity("Spot");
        e.GetTransform().Translation = position;
        e.GetTransform().Rotation = rotation;
        auto& l = e.AddComponent<SpotLightComponent>();
        l.Color = color;
        l.Intensity = intensity;
        l.Range = range;
        l.InnerAngle = inner;
        l.OuterAngle = outer;
        return e;
    }

    EditorCameraState LookAt(const glm::vec3& focal, float distance, float pitchDegrees, float yawDegrees, bool ortho = false)
    {
        EditorCameraState s;
        s.FocalPoint = focal;
        s.Distance = distance;
        s.Pitch = glm::radians(pitchDegrees);
        s.Yaw = glm::radians(yawDegrees);
        s.Orthographic = ortho;
        return s;
    }

    // A ground, a few primitives (one metal), the sun with shadows, a point and a spot light.
    Ref<Scene> BuildLitScene()
    {
        auto scene = CreateRef<Scene>();
        scene->SetName("Lit3D");
        AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 0, 0, 0 }, { 30, 1, 30 }, { 0.62f, 0.62f, 0.64f, 1 }, 0.0f, 0.8f);
        AddMesh(scene, "Box", PrimitiveMesh::Cube, { -2.2f, 0.75f, 0.5f }, { 1.5f, 1.5f, 1.5f }, { 0.85f, 0.3f, 0.25f, 1 }, 0.0f, 0.45f,
                { 0, 0.5f, 0 });
        AddMesh(scene, "Gold", PrimitiveMesh::Sphere, { 0.4f, 1.0f, 0.0f }, { 2, 2, 2 }, { 0.95f, 0.75f, 0.35f, 1 }, 1.0f, 0.25f);
        AddMesh(scene, "Column", PrimitiveMesh::Cylinder, { 2.8f, 1.0f, -1.2f }, { 1, 2, 1 }, { 0.3f, 0.6f, 0.85f, 1 }, 0.0f, 0.6f);
        AddMesh(scene, "Cone", PrimitiveMesh::Cone, { 2.4f, 0.6f, 2.0f }, { 1.2f, 1.2f, 1.2f }, { 0.4f, 0.8f, 0.35f, 1 }, 0.0f, 0.5f);
        AddSun(scene, "Sun", { -0.9f, 0.6f, 0.0f }, { 1.0f, 0.96f, 0.9f }, 3.0f, true);
        AddPointLight(scene, { -1.0f, 1.2f, 2.4f }, { 1.0f, 0.55f, 0.2f }, 12.0f, 6.0f);
        AddSpotLight(scene, { 3.5f, 4.5f, 1.5f }, { -1.2f, 0.4f, 0.0f }, { 0.3f, 0.8f, 1.0f }, 60.0f, 12.0f, 12.0f, 22.0f);
        return scene;
    }

    // Packed foliage: 4096 instances in one component, near / far LOD, HLOD clump proxies with the dithered crossfade
    // in view, the shadow set culled by the cascades. `backend`: CPU or GPU culling (the pictures must match).
    std::function<Ref<Scene>()> BuildFoliageScene(FoliageBackend backend)
    {
        return [backend] {
            auto scene = CreateRef<Scene>();
            scene->SetName("Foliage");
            AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 48, 0, 48 }, { 120, 1, 120 }, { 0.42f, 0.4f, 0.33f, 1 }, 0.0f, 0.95f);
            AddSun(scene, "Sun", { -0.75f, 0.9f, 0.0f }, { 1.0f, 0.95f, 0.85f }, 3.0f, true);
            Entity forest = scene->CreateEntity("Packed Forest");
            auto& c = forest.AddComponent<FoliageComponent>();
            FoliageTools::GenerateGrid(c, 4096, { 96, 96 }, 11);
            for (auto& i : c.Instances) i.Position.y = 0.5f * i.Scale;
            c.Settings.LODDistance = 30;
            c.Settings.CullDistance = 150;
            c.Settings.HLODDistance = 50;
            c.Settings.HLODFade = 14;
            c.Settings.HLODCellSize = 12;
            c.Settings.Backend = backend;
            return scene;
        };
    }

    // Transparent, emissive, unlit and double-sided surfaces, a row of instanced cubes, fog, bloom.
    Ref<Scene> BuildMaterialsScene()
    {
        auto scene = CreateRef<Scene>();
        scene->SetName("Materials");
        auto& s = scene->GetSettings();
        s.FogEnabled = true;
        s.FogDensity = 0.012f;
        s.Post.Bloom = true;
        AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 0, 0, 0 }, { 40, 1, 40 }, { 0.5f, 0.52f, 0.55f, 1 }, 0.0f, 0.9f);
        for (int i = 0; i < 9; i++) // identical: drawn as instances of one call
            AddMesh(scene, "Crate", PrimitiveMesh::Cube, { -6.0f + i * 1.5f, 0.5f, -4.0f }, { 1, 1, 1 }, { 0.7f, 0.55f, 0.35f, 1 }, 0.0f,
                    0.7f);
        Entity glass = AddMesh(scene, "Glass", PrimitiveMesh::Sphere, { -1.5f, 1.2f, 0.5f }, { 2.2f, 2.2f, 2.2f }, { 0.4f, 0.7f, 1.0f, 0.3f },
                               0.0f, 0.05f);
        glass.GetComponent<MeshRendererComponent>().Mat.BlendMode = MaterialBlendMode::Transparent;
        Entity tinted = AddMesh(scene, "Tinted", PrimitiveMesh::Cube, { 0.2f, 1.0f, 1.8f }, { 1.6f, 2.0f, 0.2f }, { 1.0f, 0.3f, 0.3f, 0.5f });
        tinted.GetComponent<MeshRendererComponent>().Mat.BlendMode = MaterialBlendMode::Transparent;
        tinted.GetComponent<MeshRendererComponent>().Mat.DoubleSided = true;
        Entity lamp = AddMesh(scene, "Lamp", PrimitiveMesh::Cube, { 2.5f, 0.6f, 0.0f }, { 1.2f, 1.2f, 1.2f }, { 0.1f, 0.1f, 0.1f, 1 });
        lamp.GetComponent<MeshRendererComponent>().Mat.Emission = { 1.0f, 0.6f, 0.2f };
        lamp.GetComponent<MeshRendererComponent>().Mat.EmissionStrength = 6.0f;
        Entity flat = AddMesh(scene, "Unlit", PrimitiveMesh::Cylinder, { 4.5f, 1.0f, 1.5f }, { 1, 2, 1 }, { 0.2f, 0.9f, 0.5f, 1 });
        flat.GetComponent<MeshRendererComponent>().Mat.Shader = MaterialShader::Unlit;
        Entity sheet = AddMesh(scene, "Sheet", PrimitiveMesh::Plane, { -4.5f, 1.2f, 1.0f }, { 2, 1, 2 }, { 0.9f, 0.9f, 0.3f, 1 }, 0.0f, 0.5f,
                               { 1.2f, 0.6f, 0.0f });
        sheet.GetComponent<MeshRendererComponent>().Mat.DoubleSided = true;
        AddSun(scene, "Sun", { -0.7f, -0.8f, 0.0f }, { 1.0f, 0.95f, 0.85f }, 2.5f, true);
        return scene;
    }

    // Two directional lights (the second one, with shadows, is the sun), a third without shadows,
    // a custom gradient and a large sun disc.
    Ref<Scene> BuildSkyScene()
    {
        auto scene = CreateRef<Scene>();
        scene->SetName("Sky");
        auto& s = scene->GetSettings();
        s.SkyTopColor = { 0.12f, 0.2f, 0.45f };
        s.SkyHorizonColor = { 0.98f, 0.62f, 0.35f };
        s.GroundColor = { 0.25f, 0.18f, 0.15f };
        s.Sky.Curve = 0.35f;
        s.Sky.GroundFade = 8.0f;
        s.Sky.SunSize = 5.0f;
        s.Sky.SunIntensity = 3.0f;
        s.Sky.SunGlow = 0.4f;
        AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 0, 0, 0 }, { 400, 1, 400 }, { 0.6f, 0.6f, 0.6f, 1 }, 0.0f, 0.8f);
        AddMesh(scene, "Ball", PrimitiveMesh::Sphere, { 0, 1, 0 }, { 2, 2, 2 }, { 0.9f, 0.9f, 0.92f, 1 }, 0.0f, 0.4f);
        AddMesh(scene, "Block", PrimitiveMesh::Cube, { 2.5f, 0.75f, -1.0f }, { 1.5f, 1.5f, 1.5f }, { 0.9f, 0.9f, 0.92f, 1 }, 0.0f, 0.6f);
        AddSun(scene, "Fill (no shadows)", { -0.5f, -2.2f, 0.0f }, { 0.4f, 0.55f, 1.0f }, 1.2f, false);
        AddSun(scene, "Sunset", { -0.2f, glm::pi<float>() + 0.25f, 0.0f }, { 1.0f, 0.7f, 0.45f }, 3.0f, true);
        AddSun(scene, "Rim (shadows ignored)", { -0.6f, 2.6f, 0.0f }, { 0.6f, 1.0f, 0.6f }, 0.8f, true);
        return scene;
    }

    // The lit scene through every effect: SSAO, bloom with a tint and lens dirt, chromatic
    // aberration, vignette, film grain (a still pattern: no view history), FXAA.
    // Temporal AA: thin poles, a fence of slats and sharp boxes against a bright sky and ground - edges the jitter and
    // the history resolve (or, without anti-aliasing, alias).
    Ref<Scene> BuildTemporalScene(float renderScale)
    {
        auto scene = CreateRef<Scene>();
        scene->SetName("Temporal");
        scene->GetSettings().RenderScale = renderScale;
        AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 0, 0, 0 }, { 30, 1, 30 }, { 0.75f, 0.74f, 0.70f, 1 }, 0.0f, 0.85f);
        for (int i = 0; i < 9; i++)
            AddMesh(scene, "Pole " + std::to_string(i), PrimitiveMesh::Cylinder, { -4.0f + i * 1.0f, 1.5f, -1.5f - 0.15f * i }, { 0.06f, 3.0f, 0.06f },
                    { 0.08f, 0.09f, 0.12f, 1 }, 0.0f, 0.6f, { 0.0f, 0.0f, 0.05f * (i - 4) });
        for (int i = 0; i < 14; i++)
            AddMesh(scene, "Slat " + std::to_string(i), PrimitiveMesh::Cube, { -3.2f + i * 0.5f, 0.6f, 1.2f }, { 0.12f, 1.2f, 0.06f },
                    { 0.55f, 0.25f, 0.12f, 1 }, 0.0f, 0.5f, { 0.0f, 0.3f, 0.1f });
        AddMesh(scene, "Box", PrimitiveMesh::Cube, { 2.4f, 0.8f, 0.0f }, { 1.6f, 1.6f, 1.6f }, { 0.2f, 0.35f, 0.8f, 1 }, 0.0f, 0.4f, { 0.2f, 0.7f, 0.1f });
        AddSun(scene, "Sun", { glm::radians(-50.0f), glm::radians(30.0f), 0.0f }, { 1.0f, 0.96f, 0.9f }, 3.0f, true);
        return scene;
    }

    // Temporal AA ghosting: a bright cube sweeping across a backdrop of black and white panels (a smeared history
    // would leave its colour behind on them).
    Ref<Scene> BuildGhostingScene()
    {
        auto scene = CreateRef<Scene>();
        scene->SetName("Ghosting");
        AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 0, 0, 0 }, { 30, 1, 30 }, { 0.5f, 0.5f, 0.52f, 1 }, 0.0f, 0.9f);
        for (int i = 0; i < 12; i++)
            AddMesh(scene, "Panel " + std::to_string(i), PrimitiveMesh::Cube, { -5.5f + i * 1.0f, 1.5f, -2.0f }, { 1.0f, 3.0f, 0.2f },
                    i % 2 ? glm::vec4(0.9f, 0.9f, 0.9f, 1) : glm::vec4(0.05f, 0.05f, 0.06f, 1), 0.0f, 0.8f);
        AddMesh(scene, "Mover", PrimitiveMesh::Cube, { -4.0f, 1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }, { 1.0f, 0.45f, 0.05f, 1 }, 0.0f, 0.4f);
        AddSun(scene, "Sun", { glm::radians(-45.0f), glm::radians(20.0f), 0.0f }, { 1.0f, 0.97f, 0.92f }, 3.0f, true);
        return scene;
    }

    constexpr int s_GhostFrames = 24;
    glm::vec3 GhostPosition(int frame) { return { -4.0f + 8.0f * float(frame) / float(s_GhostFrames - 1), 1.0f, 0.0f }; }
    void MoveGhost(Scene& scene, int frame)
    {
        if (Entity e = scene.FindEntityByName("Mover"))
            e.GetTransform().Translation = GhostPosition(frame);
    }

    // Temporal AA ghosting of surfaces without depth writes (docs/Rendering.md#motion-vectors-of-transparent-surfaces-particles-and-sprites):
    // the ghosting scene with its mover as a transparent cube (alpha 0.85), a blob of particles (local space, carried by
    // the mover) or a sprite - each sweeping across the panels as the cube does.
    enum class SurfaceGhost { Transparent, Particles, Sprite };
    // Orange and dark blue squares (4 x 4): detail inside the moving surface, which its history must follow.
    // A new one per scene (a cached one would outlive the GL context at exit).
    Ref<Texture2D> GhostChecker()
    {
        TextureSpecification spec;
        spec.Width = spec.Height = 32;
        spec.GenerateMips = false;
        std::vector<uint8_t> texels(32 * 32 * 4);
        for (uint32_t y = 0; y < 32; y++)
            for (uint32_t x = 0; x < 32; x++)
            {
                const bool orange = ((x / 8) + (y / 8)) % 2 == 0;
                uint8_t* t = &texels[(y * 32 + x) * 4];
                t[0] = orange ? 255 : 20;
                t[1] = orange ? 115 : 30;
                t[2] = orange ? 13 : 90;
                t[3] = 255;
            }
        Ref<Texture2D> texture = Texture2D::Create(spec);
        texture->SetData(texels.data(), uint32_t(texels.size()));
        return texture;
    }
    Ref<Scene> BuildSurfaceGhostScene(SurfaceGhost kind)
    {
        Ref<Scene> scene = BuildGhostingScene();
        Entity mover = scene->FindEntityByName("Mover");
        const glm::vec4 orange(1.0f, 0.45f, 0.05f, 1.0f);
        if (kind == SurfaceGhost::Transparent)
        {
            auto& mat = mover.GetComponent<MeshRendererComponent>().Mat;
            mat.BlendMode = MaterialBlendMode::Transparent;
            mat.Albedo = { 1.0f, 1.0f, 1.0f, 0.85f };
            mat.AlbedoMap = GhostChecker();
            mat.PreserveSpecular = false;
            return scene;
        }
        mover.RemoveComponent<MeshRendererComponent>();
        if (kind == SurfaceGhost::Sprite)
        {
            auto& sprite = mover.AddComponent<SpriteRendererComponent>();
            sprite.Texture = GhostChecker();
            return scene;
        }
        using PS = ParticleSystemComponent;
        PS& ps = mover.AddComponent<PS>();
        ps.Space = PS::SimulationSpace::Local;
        ps.Shape = PS::EmitterShape::Sphere;
        ps.ShapeRadius = 0.32f;
        ps.SpeedMin = ps.SpeedMax = 0.0f;
        ps.Gravity = glm::vec3(0.0f);
        ps.AngularVelocityMax = 0.0f;
        ps.LifetimeMin = ps.LifetimeMax = 1000.0f;
        ps.EmissionRate = 600.0f;
        ps.MaxParticles = 220; // reached in the first second: the same particles in every variant
        ps.StartSize = ps.EndSize = 0.3f;
        ps.StartColor = ps.EndColor = orange;
        ps.Additive = false;
        ps.RenderAsCircle = true;
        for (int i = 0; i < 60; i++)
            scene->UpdateEditorAnimation(1.0f / 60.0f);
        return scene;
    }
    // A frame of the sweep: the mover placed and one step of the editor's particle preview.
    void MoveSurfaceGhost(Scene& scene, int frame)
    {
        MoveGhost(scene, frame);
        scene.UpdateEditorAnimation(1.0f / 60.0f);
    }
    fs::path s_ExtraOutput; // --save-all: the checks' extra pictures go here

    Ref<Scene> BuildPostScene()
    {
        Ref<Scene> scene = BuildLitScene();
        scene->SetName("PostEffects");
        Entity lamp = AddMesh(scene, "Hot", PrimitiveMesh::Sphere, { -0.6f, 2.6f, 1.6f }, { 0.6f, 0.6f, 0.6f }, { 0, 0, 0, 1 });
        lamp.GetComponent<MeshRendererComponent>().Mat.Emission = { 1.0f, 0.9f, 0.7f };
        lamp.GetComponent<MeshRendererComponent>().Mat.EmissionStrength = 20.0f;
        auto& p = scene->GetSettings().Post;
        p.SSAO = true;
        p.Bloom = true;
        p.BloomIntensity = 0.8f;
        p.BloomTint = { 1.0f, 0.75f, 0.5f };
        p.BloomDirt = 0.8f;
        p.ChromaticAberration = 0.6f;
        p.Vignette = 0.4f;
        p.FilmGrain = 0.35f;
        p.FilmGrainSize = 1.5f;
        p.FXAA = true;
        return scene;
    }

    // Sprites (rotated, sorted, transparent), circles and rings, and text - drawn by Renderer2D.
    Ref<Scene> BuildSpritesScene()
    {
        auto scene = CreateRef<Scene>();
        scene->SetName("Sprites2D");
        auto& s = scene->GetSettings();
        s.DrawSky = false;
        s.Post.Tonemap = TonemapMode::None;
        for (int i = 0; i < 6; i++)
        {
            Entity e = scene->CreateEntity("Sprite");
            auto& t = e.GetTransform();
            t.Translation = { -5.0f + i * 2.0f, -1.5f + 0.4f * i, 0.0f };
            t.Rotation.z = 0.25f * i;
            t.Scale = { 1.6f, 1.6f, 1.0f };
            auto& sr = e.AddComponent<SpriteRendererComponent>();
            sr.Color = { 0.2f + 0.13f * i, 0.8f - 0.1f * i, 0.4f + 0.08f * i, i % 2 ? 0.6f : 1.0f };
            sr.SortingOrder = i % 3;
        }
        for (int i = 0; i < 4; i++)
        {
            Entity e = scene->CreateEntity("Circle");
            e.GetTransform().Translation = { -4.5f + i * 3.0f, 2.2f, 0.0f };
            e.GetTransform().Scale = { 1.8f, 1.8f, 1.0f };
            auto& c = e.AddComponent<CircleRendererComponent>();
            c.Color = { 1.0f, 0.8f - 0.15f * i, 0.2f + 0.2f * i, 1.0f };
            c.Thickness = i % 2 ? 0.25f : 1.0f;
            c.Fade = i == 3 ? 0.2f : 0.005f;
        }
        Entity text = scene->CreateEntity("Text");
        text.GetTransform().Translation = { -4.0f, -3.6f, 0.0f };
        text.GetTransform().Scale = { 0.8f, 0.8f, 1.0f };
        auto& label = text.AddComponent<TextComponent>();
        label.Text = "Zamin 2D: sprite, circle, text";
        label.AlignV = TextAlignV::Baseline; // starts on its first baseline (world text before alignment)
        return scene;
    }

    // Particle systems simulated for a fixed second of editor preview (the same numbers every run):
    // additive circles, alpha-blended rotating quads, a flipbook texture on a cone, a local-space
    // emitter under a turned and squeezed parent, flat (not facing the camera) quads and trails,
    // partly behind a box (depth test without depth writes).
    Ref<Scene> BuildParticlesScene()
    {
        using PS = ParticleSystemComponent;
        auto scene = CreateRef<Scene>();
        scene->SetName("Particles");
        AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 0, 0, 0 }, { 30, 1, 30 }, { 0.25f, 0.26f, 0.3f, 1 }, 0.0f, 0.9f);
        AddMesh(scene, "Occluder", PrimitiveMesh::Cube, { -0.4f, 0.6f, 2.2f }, { 1.2f, 1.2f, 1.2f }, { 0.55f, 0.4f, 0.3f, 1 });
        AddSun(scene, "Sun", { -0.9f, 0.6f, 0.0f }, { 1.0f, 0.96f, 0.9f }, 2.0f, false);
        auto add = [&](const std::string& name, const glm::vec3& position) -> PS& {
            Entity e = scene->CreateEntity(name);
            e.GetTransform().Translation = position;
            return e.AddComponent<PS>();
        };
        {
            PS& fire = add("Additive circles", { -3.0f, 0.3f, 0.0f });
            fire.Shape = PS::EmitterShape::Sphere;
            fire.ShapeRadius = 0.4f;
            fire.EmissionRate = 120.0f;
            fire.Gravity = { 0.0f, 1.5f, 0.0f };
            fire.StartSize = 0.6f;
            fire.EndSize = 0.1f;
        }
        {
            PS& smoke = add("Alpha quads", { 0.0f, 0.4f, 0.0f });
            smoke.RenderAsCircle = false;
            smoke.Additive = false;
            smoke.EmissionRate = 60.0f;
            smoke.Spread = 50.0f;
            smoke.AngularVelocityMax = 3.0f;
            smoke.StartColor = { 0.9f, 0.9f, 1.0f, 0.9f };
            smoke.EndColor = { 0.2f, 0.3f, 0.9f, 0.2f };
            smoke.StartSize = 0.5f;
            smoke.EndSize = 0.9f;
            smoke.LifetimeMin = smoke.LifetimeMax = 1.2f;
        }
        {
            PS& flame = add("Flipbook cone", { 3.0f, 0.2f, 0.0f });
            flame.Texture = TextureLibrary::Load(fs::path(ZAMIN_SOURCE_DIR) / "Projects" / "Showcase3D" / "Assets" / "Textures" / "flame_sheet.png");
            flame.Shape = PS::EmitterShape::Cone;
            flame.ConeAngle = 20.0f;
            flame.ShapeRadius = 0.3f;
            flame.RenderAsCircle = false;
            flame.Additive = false;
            flame.EmissionRate = 30.0f;
            flame.StartColor = { 1, 1, 1, 1 };
            flame.EndColor = { 1, 0.6f, 0.3f, 0.8f };
            flame.StartSize = 0.9f;
            flame.EndSize = 0.6f;
            flame.TextureSheet.Enabled = true;
            flame.TextureSheet.Columns = flame.TextureSheet.Rows = 4;
        }
        {
            Entity parent = scene->CreateEntity("Turned parent");
            parent.GetTransform().Translation = { 0.0f, 2.6f, -2.0f };
            parent.GetTransform().Rotation = { 0.4f, 0.3f, 0.6f };
            parent.GetTransform().Scale = { 1.5f, 0.7f, 1.0f };
            Entity e = scene->CreateEntity("Local circles");
            scene->SetParent(e, parent, false);
            PS& local = e.AddComponent<PS>();
            local.Space = PS::SimulationSpace::Local;
            local.Shape = PS::EmitterShape::Box;
            local.ShapeExtents = { 1.0f, 0.2f, 0.2f };
            local.Additive = false;
            local.EmissionRate = 50.0f;
            local.StartColor = { 0.3f, 1.0f, 0.4f, 1.0f };
            local.EndColor = { 1.0f, 1.0f, 0.2f, 0.0f };
        }
        {
            PS& flat = add("Flat quads", { -1.8f, 2.8f, 1.0f });
            flat.Billboard = false;
            flat.RenderAsCircle = false;
            flat.EmissionRate = 40.0f;
            flat.Spread = 180.0f;
            flat.AngularVelocityMax = 2.0f;
            flat.StartColor = { 1.0f, 0.4f, 0.8f, 1.0f };
            flat.EndColor = { 0.4f, 0.1f, 1.0f, 0.0f };
        }
        {
            PS& comet = add("Trails", { 1.6f, 2.4f, 1.2f });
            comet.EmissionRate = 12.0f;
            comet.Spread = 60.0f;
            comet.SpeedMin = comet.SpeedMax = 2.0f;
            comet.Gravity = { 0.0f, -2.0f, 0.0f };
            comet.StartSize = comet.EndSize = 0.2f;
            comet.Trails.Enabled = true;
            comet.Trails.Lifetime = 0.5f;
            comet.Trails.MinVertexDistance = 0.05f;
        }
        // One second of the editor's preview in fixed steps.
        for (int i = 0; i < 60; i++)
            scene->UpdateEditorAnimation(1.0f / 60.0f);
        return scene;
    }

    // ------------------------------------------------------------------ the sample projects
    // A scene of one of the sample projects as it is (models, textures, HDRI, particles and
    // animators as loaded - nothing is updated).
    std::function<Ref<Scene>()> ProjectScene(const std::string& project, const std::string& scenePath)
    {
        return [project, scenePath]() -> Ref<Scene> {
            fs::path dir = fs::path(ZAMIN_SOURCE_DIR) / "Projects" / project;
            fs::path file;
            std::error_code ec;
            for (auto& entry : fs::directory_iterator(dir, ec))
                if (entry.path().extension() == ".zproject")
                    file = entry.path();
            if (file.empty() || !Project::Load(file))
            {
                ZM_ERROR("The project could not be loaded: {}", dir.string());
                return nullptr;
            }
            auto scene = CreateRef<Scene>();
            SceneSerializer serializer(scene);
            if (!serializer.Deserialize(Project::GetAssetFileSystemPath(scenePath)))
            {
                ZM_ERROR("The scene could not be loaded: {} ({})", scenePath, serializer.GetLastError());
                return nullptr;
            }
            scene->ResolveAssets();
            return scene;
        };
    }

    std::vector<uint8_t> Render(const RenderCase& c);

    // The mean channel difference (R, G, B; 0..255) of two pictures inside `rect` (x0, y0, x1, y1; rows top first),
    // leaving out `hole` (an empty hole leaves out nothing).
    double MeanDifference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, glm::ivec4 rect = { 0, 0, int(s_Width), int(s_Height) },
                          glm::ivec4 hole = glm::ivec4(0))
    {
        if (a.size() != b.size() || a.size() != (size_t)s_Width * s_Height * 4)
            return 1e9;
        rect = glm::clamp(rect, glm::ivec4(0), glm::ivec4(s_Width, s_Height, s_Width, s_Height));
        double sum = 0.0;
        uint64_t count = 0;
        for (int y = rect.y; y < rect.w; y++)
            for (int x = rect.x; x < rect.z; x++)
            {
                if (x >= hole.x && x < hole.z && y >= hole.y && y < hole.w)
                    continue;
                const size_t i = ((size_t)y * s_Width + x) * 4;
                for (int ch = 0; ch < 3; ch++)
                    sum += std::abs(int(a[i + ch]) - int(b[i + ch]));
                count += 3;
            }
        return count ? sum / double(count) : 0.0;
    }

    // Anti-aliasing error: the mean channel difference from the supersampled picture over the pixels where the plain
    // (aliased) frame differs from it noticeably - the edges (flat areas match either way and only dilute the number).
    std::pair<double, double> EdgeErrors(const std::vector<uint8_t>& candidate, const std::vector<uint8_t>& plain, const std::vector<uint8_t>& reference)
    {
        if (candidate.size() != reference.size() || plain.size() != reference.size())
            return { 1e9, 0.0 };
        double candidateSum = 0.0, plainSum = 0.0;
        uint64_t count = 0;
        for (size_t i = 0; i < reference.size(); i += 4)
        {
            int edge = 0;
            for (int ch = 0; ch < 3; ch++)
                edge = std::max(edge, std::abs(int(plain[i + ch]) - int(reference[i + ch])));
            if (edge <= 24)
                continue;
            for (int ch = 0; ch < 3; ch++)
            {
                candidateSum += std::abs(int(candidate[i + ch]) - int(reference[i + ch]));
                plainSum += std::abs(int(plain[i + ch]) - int(reference[i + ch]));
            }
            count += 3;
        }
        return count ? std::pair{ candidateSum / double(count), plainSum / double(count) } : std::pair{ 0.0, 0.0 };
    }

    // The screen rectangle (pixels, rows top first) of a unit cube at `position`, seen by the case's camera.
    glm::ivec4 ScreenRect(const RenderCase& c, const glm::vec3& position, float margin)
    {
        EditorCamera camera;
        camera.SetViewportSize((float)s_Width, (float)s_Height);
        camera.SetViewState(c.Camera);
        const glm::mat4 vp = camera.GetViewProjection();
        glm::vec2 lo(1e9f), hi(-1e9f);
        for (int k = 0; k < 8; k++)
        {
            const glm::vec3 corner = position + glm::vec3(k & 1 ? 0.5f : -0.5f, k & 2 ? 0.5f : -0.5f, k & 4 ? 0.5f : -0.5f);
            const glm::vec4 clip = vp * glm::vec4(corner, 1.0f);
            const glm::vec2 pixel = { (clip.x / clip.w * 0.5f + 0.5f) * s_Width, (0.5f - clip.y / clip.w * 0.5f) * s_Height };
            lo = glm::min(lo, pixel);
            hi = glm::max(hi, pixel);
        }
        return { int(lo.x - margin), int(lo.y - margin), int(hi.x + margin), int(hi.y + margin) };
    }

    // A variant of a case: one frame (or `frames`), temporal AA on or off, another scene.
    RenderCase Variant(const RenderCase& c, bool temporal, int frames, std::function<Ref<Scene>()> build = {})
    {
        RenderCase v = c;
        v.TemporalAA = temporal;
        v.Frames = frames;
        v.Check = nullptr;
        if (build)
            v.Build = std::move(build);
        return v;
    }

    // 256 local lights over a field of pillars: 250 coloured point lights on a grid and 6 spot lights, a dim moon.
    Ref<Scene> BuildManyLightsScene()
    {
        Ref<Scene> scene = CreateRef<Scene>();
        scene->GetSettings().AmbientIntensity = 0.08f;
        scene->GetSettings().SkyTopColor = { 0.02f, 0.02f, 0.05f };
        scene->GetSettings().SkyHorizonColor = { 0.06f, 0.05f, 0.08f };
        AddSun(scene, "Moon", { glm::radians(-60.0f), glm::radians(20.0f), 0.0f }, { 0.5f, 0.6f, 1.0f }, 0.15f, true);
        AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 0, 0, 0 }, { 44, 1, 44 }, { 0.5f, 0.5f, 0.5f, 1 }, 0.0f, 0.8f);
        for (int z = 0; z < 7; z++)
            for (int x = 0; x < 7; x++)
                AddMesh(scene, "Pillar", (x + z) % 3 == 0 ? PrimitiveMesh::Cylinder : PrimitiveMesh::Cube, { x * 5.5f - 16.5f, 1.5f, z * 5.5f - 16.5f },
                        { 1.2f, 3.0f, 1.2f }, { 0.8f, 0.78f, 0.74f, 1 }, (x * z) % 4 == 0 ? 1.0f : 0.0f, 0.35f);
        NightCity::CityRandom rng(42);
        for (int i = 0; i < 250; i++)
        {
            const glm::vec3 color(0.3f + 0.7f * rng.Unit(), 0.3f + 0.7f * rng.Unit(), 0.3f + 0.7f * rng.Unit());
            AddPointLight(scene, { (i % 25) * 1.7f - 20.4f + rng.Range(-0.4f, 0.4f), rng.Range(0.3f, 2.5f), (i / 25) * 4.2f - 18.9f }, color,
                          rng.Range(2.0f, 6.0f), rng.Range(1.5f, 4.0f));
        }
        for (int i = 0; i < 6; i++)
            AddSpotLight(scene, { i * 6.0f - 15.0f, 6.0f, 2.0f }, { glm::radians(-90.0f), 0.0f, 0.0f }, { 1.0f, 0.9f, 0.7f }, 60.0f, 9.0f, 15.0f, 28.0f);
        return scene;
    }

    // Local light shadows: a dark yard, a few casters, and the light(s) given. `shadows` false: the same lights cast none.
    Ref<Scene> BuildLocalShadowYard()
    {
        Ref<Scene> scene = CreateRef<Scene>();
        scene->GetSettings().AmbientIntensity = 0.05f;
        scene->GetSettings().SkyTopColor = { 0.02f, 0.02f, 0.04f };
        scene->GetSettings().SkyHorizonColor = { 0.04f, 0.04f, 0.06f };
        AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 0, 0, 0 }, { 24, 1, 24 }, { 0.7f, 0.7f, 0.7f, 1 }, 0.0f, 0.85f);
        AddMesh(scene, "Crate", PrimitiveMesh::Cube, { -1.2f, 0.6f, 0.4f }, { 1.2f, 1.2f, 1.2f }, { 0.8f, 0.5f, 0.3f, 1 }, 0.0f, 0.6f);
        AddMesh(scene, "Ball", PrimitiveMesh::Sphere, { 1.4f, 0.7f, -0.6f }, { 1.4f, 1.4f, 1.4f }, { 0.4f, 0.6f, 0.9f, 1 }, 0.0f, 0.4f);
        AddMesh(scene, "Post", PrimitiveMesh::Cylinder, { 0.3f, 1.0f, 1.8f }, { 0.4f, 2.0f, 0.4f }, { 0.8f, 0.8f, 0.8f, 1 }, 1.0f, 0.3f);
        return scene;
    }

    Ref<Scene> BuildSpotShadowScene(bool shadows)
    {
        Ref<Scene> scene = BuildLocalShadowYard();
        Entity spot = AddSpotLight(scene, { -2.5f, 4.5f, 2.5f }, { glm::radians(-60.0f), glm::radians(-40.0f), 0.0f }, { 1.0f, 0.92f, 0.8f }, 90.0f, 14.0f,
                                   25.0f, 40.0f);
        spot.GetComponent<SpotLightComponent>().CastShadows = shadows;
        return scene;
    }

    Ref<Scene> BuildPointShadowScene(bool shadows)
    {
        Ref<Scene> scene = BuildLocalShadowYard();
        Entity point = AddPointLight(scene, { 0.1f, 1.6f, 0.1f }, { 1.0f, 0.85f, 0.6f }, 40.0f, 9.0f);
        point.GetComponent<PointLightComponent>().CastShadows = shadows;
        return scene;
    }

    // 24 shadowed lights (12 point, 12 spot; every other one static) over rows of pillars: the budget (8) picks the closest.
    Ref<Scene> BuildManyShadowedLightsScene()
    {
        Ref<Scene> scene = CreateRef<Scene>();
        scene->GetSettings().AmbientIntensity = 0.05f;
        scene->GetSettings().SkyTopColor = { 0.02f, 0.02f, 0.05f };
        scene->GetSettings().SkyHorizonColor = { 0.05f, 0.05f, 0.07f };
        AddMesh(scene, "Ground", PrimitiveMesh::Plane, { 0, 0, 0 }, { 40, 1, 40 }, { 0.6f, 0.6f, 0.6f, 1 }, 0.0f, 0.8f);
        NightCity::CityRandom rng(7);
        for (int i = 0; i < 24; i++)
        {
            const float x = (i % 6) * 5.0f - 12.5f, z = (i / 6) * 6.0f - 9.0f;
            AddMesh(scene, "Pillar", i % 3 == 0 ? PrimitiveMesh::Cylinder : PrimitiveMesh::Cube, { x + 1.0f, 1.0f, z + 0.8f }, { 0.8f, 2.0f, 0.8f },
                    { 0.8f, 0.78f, 0.74f, 1 }, 0.0f, 0.5f);
            const glm::vec3 color(0.5f + 0.5f * rng.Unit(), 0.5f + 0.5f * rng.Unit(), 0.5f + 0.5f * rng.Unit());
            Entity light = i % 2 == 0 ? AddPointLight(scene, { x - 0.8f, 2.2f, z - 0.8f }, color, 24.0f, 5.5f)
                                      : AddSpotLight(scene, { x - 1.2f, 4.0f, z - 1.0f }, { glm::radians(-60.0f), glm::radians(-45.0f), 0.0f }, color, 60.0f,
                                                     9.0f, 20.0f, 38.0f);
            if (auto* p = light.TryGetComponent<PointLightComponent>())
            {
                p->CastShadows = true;
                p->StaticShadow = i % 4 == 0;
            }
            if (auto* sp = light.TryGetComponent<SpotLightComponent>())
            {
                sp->CastShadows = true;
                sp->StaticShadow = i % 4 == 1;
            }
        }
        return scene;
    }

    // The mean difference over the picture (RGB), and whether `a` is darker than `b` somewhere by more than `by`.
    int DarkerPixels(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int by)
    {
        int count = 0;
        for (size_t i = 0; i + 3 < a.size() && a.size() == b.size(); i += 4)
            if (int(b[i]) + int(b[i + 1]) + int(b[i + 2]) - int(a[i]) - int(a[i + 1]) - int(a[i + 2]) > by * 3)
                count++;
        return count;
    }

    int BrighterPixels(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int by) { return DarkerPixels(b, a, by); }

    // The stress sample's city (a smaller one) for the occlusion culling cases.
    NightCity::CityOptions OcclusionCityOptions()
    {
        NightCity::CityOptions o;
        o.Blocks = 8;
        o.MaxLights = 320;
        o.LampSpacing = 12.0f;
        o.PropsPerCourtyard = 5;
        return o;
    }

    Ref<Scene> BuildOcclusionCity()
    {
        Ref<Scene> scene = CreateRef<Scene>();
        NightCity::BuildCity(*scene, OcclusionCityOptions());
        return scene;
    }

    // A fast fly-through: 13 m a frame along a street, a sharp turn into the crossing street after frame 7.
    EditorCameraState CityCamera(int frame)
    {
        const NightCity::CityCameraPose pose = NightCity::CityCameraAt(OcclusionCityOptions(), 0.1f + frame * 0.325f, 40.0f);
        const glm::vec3 forward = glm::quat(glm::vec3(pose.Pitch, pose.Yaw, 0.0f)) * glm::vec3(0, 0, -1);
        EditorCameraState s;
        s.Distance = 1.0f;
        s.FocalPoint = pose.Position + forward * s.Distance;
        s.Pitch = -pose.Pitch;
        s.Yaw = -pose.Yaw;
        return s;
    }

    // The largest channel difference between two pictures (RGB).
    int MaxDifference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
    {
        if (a.size() != b.size())
            return 256;
        int largest = 0;
        for (size_t i = 0; i < a.size(); i++)
            if (i % 4 != 3)
                largest = std::max(largest, std::abs(int(a[i]) - int(b[i])));
        return largest;
    }

    std::vector<RenderCase> MakeCases()
    {
        std::vector<RenderCase> cases;
        cases.push_back({ "Lit3D", "PBR primitives, the sun's shadow (cascades), point and spot lights, a gradient sky",
                          BuildLitScene, LookAt({ 0, 1, 0 }, 11.0f, 25.0f, 30.0f) });
        {
            RenderCase c{ "Lit3D_NoCulling", "Lit3D: frustum culling and instancing off - must come out the same", BuildLitScene,
                          LookAt({ 0, 1, 0 }, 11.0f, 25.0f, 30.0f), "Lit3D" };
            c.NoCullingOrInstancing = true;
            cases.push_back(c);
        }
        cases.push_back({ "Materials", "Transparent (sorted), emissive + bloom, unlit, two-sided, an instanced row, fog",
                          BuildMaterialsScene, LookAt({ 0, 1, 0 }, 13.0f, 20.0f, -15.0f) });
        cases.push_back({ "Sky", "Several suns (only one casts a shadow), the sky gradient's curve and a big sun disk",
                          BuildSkyScene, LookAt({ 0, 2.5f, 0 }, 10.0f, -2.0f, 0.0f) });
        cases.push_back({ "PostEffects", "SSAO, bloom tint and lens dirt, chromatic aberration, vignette, film grain, FXAA",
                          BuildPostScene, LookAt({ 0, 1, 0 }, 11.0f, 25.0f, 30.0f) });
        {
            RenderCase c{ "DebugNormals", "Debug view: normals (no tonemapping)", BuildLitScene,
                          LookAt({ 0, 1, 0 }, 11.0f, 25.0f, 30.0f) };
            c.Options.DebugView = RenderDebugView::Normals;
            cases.push_back(c);
        }
        cases.push_back({ "Sprites2D", "Renderer2D: sprites (rotated, transparent, sorted), circles and rings, text",
                          BuildSpritesScene, LookAt({ 0, 0, 0 }, 9.0f, 0.0f, 0.0f, true) });
        cases.push_back({ "Particles", "Particles: additive circles, transparent quads, flipbook, local space, flat quads, trails "
                          "(billboards with GPU instancing)", BuildParticlesScene, LookAt({ 0, 1.4f, 0 }, 10.0f, 12.0f, 15.0f) });
        {
            RenderCase c{ "Particles_NoInstancing", "Particles: instancing off (every particle in the 2D batch) - must come out the same",
                          BuildParticlesScene, LookAt({ 0, 1.4f, 0 }, 10.0f, 12.0f, 15.0f), "Particles" };
            c.NoCullingOrInstancing = true;
            cases.push_back(c);
        }
        cases.push_back({ "Foliage", "Packed foliage: 4096 instances, GPU compute culling (CPU without GL 4.3), near/far LOD, HLOD "
                          "clump proxies with the dithered crossfade, the culled shadow set", BuildFoliageScene(FoliageBackend::Auto),
                          LookAt({ 44, 0, 44 }, 40.0f, 22.0f, 205.0f) });
        {
            RenderCase c{ "Foliage_CPU", "Foliage: the CPU culling path - must come out the same", BuildFoliageScene(FoliageBackend::CPU),
                          LookAt({ 44, 0, 44 }, 40.0f, 22.0f, 205.0f), "Foliage" };
            cases.push_back(c);
        }
        {
            RenderCase c{ "FoliageLODDebug", "Foliage: the LOD/HLOD debug colours (near green, far yellow, HLOD magenta)",
                          BuildFoliageScene(FoliageBackend::Auto), LookAt({ 44, 0, 44 }, 40.0f, 22.0f, 205.0f) };
            c.FoliageLODDebug = true;
            cases.push_back(c);
        }
        cases.push_back({ "Showcase3D", "The Showcase3D sample: models, textures, HDRI, a skinned mesh",
                          ProjectScene("Showcase3D", "Scenes/Showcase.zscene"), LookAt({ 0, 1.5f, 0 }, 22.0f, 22.0f, 20.0f) });
        cases.push_back({ "Platformer2D", "The Platformer2D sample: tilemap, sprites, text",
                          ProjectScene("Platformer2D", "Scenes/Level1.zscene"), LookAt({ 8, 3, 0 }, 14.0f, 0.0f, 0.0f, true) });
        {
            RenderCase c{ "SelectionOutline", "The editor's selection outline: a skinned model, a sphere behind another object (its dim part), "
                          "multi-selection, hover, text", ProjectScene("Showcase3D", "Scenes/Showcase.zscene"),
                          LookAt({ -1.5f, 1.2f, 0.0f }, 15.0f, 16.0f, -38.0f) };
            c.Outline = { "Tentacle", "Title", "Cube 5", "Sphere 6" }; // Sphere 6 behind the hovered Hero Sphere
            c.OutlineHover = "Hero Sphere";
            cases.push_back(c);
        }
        {
            // The jittered frames accumulated: closer to a 2x2 supersampled picture than the plain frame is.
            RenderCase c{ "TAAConvergence", "Temporal AA, 24 frames of a still view: thin poles, slats and edges converge towards a "
                                            "supersampled picture",
                          [] { return BuildTemporalScene(1.0f); }, LookAt({ 0, 1.2f, 0 }, 9.0f, 14.0f, 20.0f) };
            c.Frames = 24;
            c.TemporalAA = true;
            c.Check = [](const RenderCase& c, const std::vector<uint8_t>& taa) -> std::string {
                const std::vector<uint8_t> plain = Render(Variant(c, false, 1));
                const std::vector<uint8_t> ssaa = Render(Variant(c, false, 1, [] { return BuildTemporalScene(2.0f); }));
                const auto [taaError, plainError] = EdgeErrors(taa, plain, ssaa);
                std::printf("       edges, difference from 2x2 supersampling: temporal AA %.3f, no anti-aliasing %.3f (whole picture %.3f / %.3f)\n",
                            taaError, plainError, MeanDifference(taa, ssaa), MeanDifference(plain, ssaa));
                return taaError < 0.7 * plainError ? "" : std::format("temporal AA {:.3f} is not below 0.7 x the plain frame's {:.3f}", taaError, plainError);
            };
            cases.push_back(c);
        }
        {
            // Half the pixels, upscaled by temporal AA: closer to the supersampled picture than the linear upscale.
            RenderCase c{ "TAAUpscale", "Temporal upscaling: render scale 0.5, 32 frames, TAA reconstructs the full resolution",
                          [] { return BuildTemporalScene(0.5f); }, LookAt({ 0, 1.2f, 0 }, 9.0f, 14.0f, 20.0f) };
            c.Frames = 32;
            c.TemporalAA = true;
            c.Check = [](const RenderCase& c, const std::vector<uint8_t>& taa) -> std::string {
                const std::vector<uint8_t> linear = Render(Variant(c, false, 1));
                const std::vector<uint8_t> ssaa = Render(Variant(c, false, 1, [] { return BuildTemporalScene(2.0f); }));
                const auto [taaError, linearError] = EdgeErrors(taa, linear, ssaa);
                std::printf("       edges, difference from 2x2 supersampling: temporal upscale %.3f, linear upscale %.3f (whole picture %.3f / %.3f)\n",
                            taaError, linearError, MeanDifference(taa, ssaa), MeanDifference(linear, ssaa));
                return taaError < 0.85 * linearError ? "" : std::format("temporal upscale {:.3f} is not below 0.85 x the linear upscale's {:.3f}", taaError, linearError);
            };
            cases.push_back(c);
        }
        {
            // A cube sweeping over black and white panels, 0.35 m a frame: its motion vectors and the clamp leave no
            // trail - where it was matches the plain frame of where it is now.
            RenderCase c{ "TAAGhosting", "Temporal AA on a moving object: no trail behind a cube sweeping across high-contrast panels",
                          BuildGhostingScene, LookAt({ 0, 1.2f, 0 }, 10.0f, 8.0f, 0.0f) };
            c.Frames = s_GhostFrames;
            c.TemporalAA = true;
            c.Animate = MoveGhost;
            c.Check = [](const RenderCase& c, const std::vector<uint8_t>& taa) -> std::string {
                RenderCase still = Variant(c, false, 1);
                still.Animate = [](Scene& scene, int) { MoveGhost(scene, s_GhostFrames - 1); };
                const std::vector<uint8_t> plain = Render(still);
                // Where the cube went over the last frames, without where it is now.
                glm::ivec4 trail = ScreenRect(c, GhostPosition(s_GhostFrames - 9), 0.0f);
                const glm::ivec4 last = ScreenRect(c, GhostPosition(s_GhostFrames - 2), 0.0f);
                trail = { std::min(trail.x, last.x), std::min(trail.y, last.y), std::max(trail.z, last.z), std::max(trail.w, last.w) };
                const glm::ivec4 now = ScreenRect(c, GhostPosition(s_GhostFrames - 1), 6.0f);
                const double trailError = MeanDifference(taa, plain, trail, now), wholeError = MeanDifference(taa, plain);
                std::printf("       difference from the plain frame: behind the cube %.3f, whole picture %.3f\n", trailError, wholeError);
                return trailError < 6.0 ? "" : std::format("a trail behind the moving cube: {:.3f} > 6 behind it", trailError);
            };
            cases.push_back(c);
        }
        {
            // Surfaces that write no depth, moving under temporal AA: with their motion vectors (and view depth) no
            // trail where they were - compared with the plain frame of where they are now, and with the same sweep
            // without surface motion vectors (only opaque meshes have them: their trail).
            struct Ghost
            {
                const char* Name;
                const char* Description;
                SurfaceGhost Kind;
            };
            for (const Ghost g : { Ghost{ "TAAGhostingTransparent", "Temporal AA on a moving transparent checkered cube (alpha 0.85): its motion vectors, no smear or trail",
                                          SurfaceGhost::Transparent },
                                   Ghost{ "TAAGhostingParticles", "Temporal AA on a moving blob of particles: their motion vectors, no trail",
                                          SurfaceGhost::Particles },
                                   Ghost{ "TAAGhostingSprite", "Temporal AA on a moving checkered sprite in a 3D scene: its motion vectors, no smear or trail",
                                          SurfaceGhost::Sprite } })
            {
                const SurfaceGhost kind = g.Kind;
                RenderCase c{ g.Name, g.Description, [kind] { return BuildSurfaceGhostScene(kind); }, LookAt({ 0, 1.2f, 0 }, 10.0f, 8.0f, 0.0f) };
                c.Frames = s_GhostFrames;
                c.TemporalAA = true;
                c.Animate = MoveSurfaceGhost;
                c.Check = [kind](const RenderCase& c, const std::vector<uint8_t>& taa) -> std::string {
                    const RenderStatistics stats = Renderer::GetStats(); // (the last frame of the sweep)
                    const uint32_t vectors = kind == SurfaceGhost::Transparent ? stats.TransparentMotionMeshes : stats.SurfaceMotionQuads;
                    TemporalAA::SetSurfaceMotionVectors(false);
                    const std::vector<uint8_t> without = Render(Variant(c, true, s_GhostFrames));
                    const RenderStatistics withoutStats = Renderer::GetStats();
                    TemporalAA::SetSurfaceMotionVectors(true);
                    RenderCase still = Variant(c, false, 1);
                    still.Animate = [](Scene& scene, int) { MoveSurfaceGhost(scene, s_GhostFrames - 1); };
                    const std::vector<uint8_t> plain = Render(still);
                    glm::ivec4 trail = ScreenRect(c, GhostPosition(s_GhostFrames - 9), 0.0f);
                    const glm::ivec4 last = ScreenRect(c, GhostPosition(s_GhostFrames - 2), 0.0f);
                    trail = { std::min(trail.x, last.x), std::min(trail.y, last.y), std::max(trail.z, last.z), std::max(trail.w, last.w) };
                    const glm::ivec4 now = ScreenRect(c, GhostPosition(s_GhostFrames - 1), 6.0f);
                    const double trailError = MeanDifference(taa, plain, trail, now), trailWithout = MeanDifference(without, plain, trail, now);
                    const glm::ivec4 on = ScreenRect(c, GhostPosition(s_GhostFrames - 1), 0.0f);
                    const double nowError = MeanDifference(taa, plain, on), nowWithout = MeanDifference(without, plain, on);
                    const glm::ivec4 sweep = { std::min(trail.x, on.x), std::min(trail.y, on.y), std::max(trail.z, on.z), std::max(trail.w, on.w) };
                    const double sweepError = MeanDifference(taa, plain, sweep), sweepWithout = MeanDifference(without, plain, sweep);
                    std::printf("       %u surface motion %s; difference from the plain frame: behind it %.3f (without surface motion vectors %.3f), "
                                "on it %.3f (%.3f), its sweep %.3f (%.3f), whole picture %.3f (%.3f)\n",
                                vectors, kind == SurfaceGhost::Transparent ? "mesh(es)" : "quads", trailError, trailWithout, nowError, nowWithout, sweepError,
                                sweepWithout, MeanDifference(taa, plain), MeanDifference(without, plain));
                    if (!s_ExtraOutput.empty())
                    {
                        Image::WritePNG((s_ExtraOutput / (c.Name + ".without-surface-motion.png")).string(), s_Width, s_Height, 4, without.data());
                        Image::WritePNG((s_ExtraOutput / (c.Name + ".plain.png")).string(), s_Width, s_Height, 4, plain.data());
                    }
                    if (vectors == 0)
                        return "no surface wrote motion vectors";
                    if ((kind == SurfaceGhost::Transparent ? withoutStats.TransparentMotionMeshes : withoutStats.SurfaceMotionQuads) != 0)
                        return "surface motion vectors were written while switched off";
                    if (trailError >= 6.0)
                        return std::format("a trail behind the moving surface: {:.3f} > 6 behind it", trailError);
                    if (kind == SurfaceGhost::Sprite)
                    {
                        // A sprite writes depth: without its vectors the resolve's disocclusion test already drops its
                        // trail (and its leading edge's history); its vectors keep the detail inside it in place, which
                        // the bilinear history softens - no better by these numbers, never a trail.
                        return trailError <= trailWithout + 0.25 ? ""
                                                                : std::format("the trail {:.3f} is above the one without surface motion vectors ({:.3f})",
                                                                              trailError, trailWithout);
                    }
                    // Without depth of its own the surface's history came from the same pixel (smeared inside it, a trail
                    // behind it): closer to the plain frame over its whole sweep with its vectors.
                    if (trailError > trailWithout)
                        return std::format("the trail {:.3f} is above the one without surface motion vectors ({:.3f})", trailError, trailWithout);
                    return sweepError < 0.9 * sweepWithout
                               ? ""
                               : std::format("over its sweep {:.3f} is not below 0.9 x the difference without surface motion vectors ({:.3f})", sweepError,
                                             sweepWithout);
                };
                cases.push_back(c);
            }
        }
        {
            // Clustered lights: 256 lights, each pixel adds only its cluster's. The same picture as a 1 x 1 x 1 grid - one
            // cluster listing every light, the plain loop over all of them.
            RenderCase c{ "ManyLights", "256 point and spot lights, clustered (16 x 9 x 24): the same picture as one cluster with every light",
                          BuildManyLightsScene, LookAt({ 0, 0.5f, 0 }, 26.0f, 38.0f, 30.0f) };
            c.Check = [](const RenderCase& c, const std::vector<uint8_t>& clustered) -> std::string {
                // The GPU build (a compute pass, GL 4.3) once more with every cluster's list read back and compared with
                // the CPU build of the same grid (LightClusterGrid::Assign, the oracle); then the CPU build's picture.
                const bool gpu = Renderer3D::IsGPULightClustersActive();
                Renderer3D::SetLightClusterValidation(true);
                const std::vector<uint8_t> validated = Render(Variant(c, false, 1));
                Renderer3D::SetLightClusterValidation(false);
                const RenderStatistics stats = Renderer::GetStats(); // (the validated frame: its statistics are exact)
                Renderer3D::SetGPULightClusters(false);
                const std::vector<uint8_t> cpuBuilt = Render(Variant(c, false, 1));
                const RenderStatistics cpuStats = Renderer::GetStats();
                Renderer3D::SetGPULightClusters(true);
                RenderCase plain = Variant(c, false, 1);
                plain.ClusterGrid = { 1, 1, 1 };
                const std::vector<uint8_t> all = Render(plain);
                const int largest = MaxDifference(clustered, all), fromCPU = MaxDifference(clustered, cpuBuilt);
                std::printf("       %u lights, %u clustered, %u references, at most %u in a cluster, %u dropped; largest difference from the plain loop %d\n",
                            stats.LocalLights, stats.ClusteredLights, stats.LightClusterReferences, stats.LightClusterMax, stats.LightClusterOverflow, largest);
                std::printf("       %s build: %u clusters checked against the CPU build (%u references), %u differ; the CPU build's picture differs by %d "
                            "(%u references)\n",
                            gpu ? "GPU" : "CPU (no GL 4.3)", stats.LightClusterValidated, stats.LightClusterValidatedReferences, stats.LightClusterMismatches,
                            fromCPU, cpuStats.LightClusterReferences);
                if (stats.LocalLights != 256 || stats.LightClusterOverflow != 0)
                    return std::format("{} lights given, {} dropped (256 and 0 expected)", stats.LocalLights, stats.LightClusterOverflow);
                if (gpu && (stats.LightClusterGPUBuilds == 0 || stats.LightClusterValidated == 0))
                    return "the GPU light cluster build did not run";
                if (stats.LightClusterMismatches != 0)
                    return std::format("{} clusters of the GPU build differ from the CPU build", stats.LightClusterMismatches);
                if (gpu && (stats.LightClusterReferences != cpuStats.LightClusterReferences || stats.ClusteredLights != cpuStats.ClusteredLights))
                    return "the GPU and CPU builds' statistics differ";
                if (fromCPU != 0 || MaxDifference(validated, clustered) != 0)
                    return std::format("the GPU build's picture differs from the CPU build's by {}", fromCPU);
                return largest <= 1 ? "" : std::format("the clustered picture differs from the plain loop by {} (at most 1)", largest);
            };
            cases.push_back(c);
        }
        {
            // Local light shadows: a spot light's cone (one perspective view of the atlas) and a point light's cube (six). Each
            // picture is checked against the same scene without the shadow: darker where a caster blocks the light, never
            // brighter anywhere.
            auto shadowCheck = [](uint32_t views, std::function<Ref<Scene>()> unshadowed) {
                return [views, unshadowed](const RenderCase& c, const std::vector<uint8_t>& shadowed) -> std::string {
                    const RenderStatistics stats = Renderer::GetStats();
                    const std::vector<uint8_t> lit = Render(Variant(c, false, 1, unshadowed));
                    const int darker = DarkerPixels(shadowed, lit, 24), brighter = BrighterPixels(shadowed, lit, 2);
                    std::printf("       %u shadowed light(s), %u views, %u caster draws; %d pixels darker than without the shadow, %d brighter\n",
                                stats.LocalShadowLights, stats.LocalShadowViews, stats.LocalShadowCasters, darker, brighter);
                    if (!Renderer3D::AreLocalShadowsSupported())
                        return "";
                    if (stats.LocalShadowLights != 1 || stats.LocalShadowViews != views)
                        return std::format("{} lights / {} views shadowed (1 / {} expected)", stats.LocalShadowLights, stats.LocalShadowViews, views);
                    if (darker < 2000)
                        return std::format("only {} pixels in shadow", darker);
                    return brighter == 0 ? "" : std::format("{} pixels brighter than without the shadow", brighter);
                };
            };
            RenderCase spot{ "SpotShadow", "A spot light's shadow: one perspective view in the local shadow atlas, PCF 3x3",
                             [] { return BuildSpotShadowScene(true); }, LookAt({ 0, 0.5f, 0 }, 9.0f, 35.0f, 20.0f) };
            spot.Check = shadowCheck(1, [] { return BuildSpotShadowScene(false); });
            cases.push_back(spot);
            RenderCase point{ "PointShadow", "A point light's shadow: a cube of six views in the local shadow atlas, PCF 3x3",
                              [] { return BuildPointShadowScene(true); }, LookAt({ 0, 0.5f, 0 }, 9.0f, 40.0f, -25.0f) };
            point.Check = shadowCheck(6, [] { return BuildPointShadowScene(false); });
            cases.push_back(point);
        }
        {
            // 24 shadowed lights, a budget of 8: the closest get a shadow (the rest light without one), the static ones keep
            // their tiles on the second frame (not drawn again).
            RenderCase c{ "ManyShadowedLights", "24 shadowed point and spot lights within a budget of 8; static ones kept from the frame before",
                          BuildManyShadowedLightsScene, LookAt({ 0, 0.5f, 0 }, 16.0f, 35.0f, 10.0f) };
            c.Frames = 2;
            c.Check = [](const RenderCase&, const std::vector<uint8_t>&) -> std::string {
                const RenderStatistics stats = Renderer::GetStats(); // the second frame
                std::printf("       %u lights ask, %u shadowed (%u left out), %u kept from the first frame, %u views drawn, %u caster draws\n",
                            stats.LocalShadowCandidates, stats.LocalShadowLights, stats.LocalShadowSkipped, stats.LocalShadowCached, stats.LocalShadowViews,
                            stats.LocalShadowCasters);
                if (!Renderer3D::AreLocalShadowsSupported())
                    return "";
                if (stats.LocalShadowCandidates != 24 || stats.LocalShadowLights != ShadowSettings().LocalLights)
                    return std::format("{} of {} lights shadowed ({} of 24 expected)", stats.LocalShadowLights, stats.LocalShadowCandidates,
                                       ShadowSettings().LocalLights);
                if (stats.LocalShadowCached == 0)
                    return "no static light's tiles were kept";
                return stats.LocalShadowLights + stats.LocalShadowSkipped <= 24 ? "" : "the counts do not add up";
            };
            cases.push_back(c);
        }
        {
            // Occlusion culling on a fast fly-through of the stress city (13 m a frame, a sharp turn): every frame the
            // same picture as without occlusion culling - nothing visible is ever dropped, also right after the turn.
            RenderCase c{ "OcclusionCity", "Occlusion culling on a fast camera through a dense city: each frame the same as without it",
                          BuildOcclusionCity, CityCamera(0) };
            c.Frames = 10;
            c.CameraPath = CityCamera;
            c.Check = [](const RenderCase& c, const std::vector<uint8_t>&) -> std::string {
                // Both paths: the GPU test (indirect draws; every test also read back and compared with the CPU's resolution
                // of the same pyramid - OcclusionDrawList::Resolve, the oracle) and the readback path.
                uint32_t culled = 0, tested = 0, validated = 0;
                const bool gpu = Renderer3D::IsGPUOcclusionActive();
                Renderer3D::SetOcclusionValidation(true);
                for (bool readback : { false, true })
                {
                    if (!readback && !gpu)
                    {
                        std::printf("       the GPU test is not supported on this context: only the readback path is checked\n");
                        continue;
                    }
                    for (int frames : { 1, 2, 4, 7, 8, 9, 10 })
                    {
                        RenderCase on = Variant(c, false, frames);
                        on.ReadbackOcclusion = readback;
                        const std::vector<uint8_t> withOcclusion = Render(on);
                        const RenderStatistics stats = Renderer::GetStats();
                        culled += stats.OcclusionCulled;
                        tested += stats.OcclusionTested;
                        validated += stats.OcclusionValidated;
                        RenderCase off = on;
                        off.NoOcclusion = true;
                        const int largest = MaxDifference(withOcclusion, Render(off));
                        std::printf("       %s frame %2d: %u candidates, %u occluders, %u tested in %u draws, %u culled (%u checked against the CPU, %u differ); "
                                    "largest difference without occlusion culling %d\n",
                                    readback ? "readback" : "GPU     ", frames, stats.OcclusionCandidates, stats.OcclusionOccluders, stats.OcclusionTested,
                                    stats.OcclusionIndirectDraws, stats.OcclusionCulled, stats.OcclusionValidated, stats.OcclusionMismatches, largest);
                        if (largest > 0)
                        {
                            Renderer3D::SetOcclusionValidation(false);
                            return std::format("{} path, frame {}: the picture differs from the one without occlusion culling by {}",
                                               readback ? "readback" : "GPU", frames, largest);
                        }
                        if (stats.OcclusionMismatches > 0)
                        {
                            Renderer3D::SetOcclusionValidation(false);
                            return std::format("GPU path, frame {}: {} of the GPU test's results differ from the CPU oracle", frames, stats.OcclusionMismatches);
                        }
                        if (!readback && stats.OcclusionGPUScenes == 0)
                        {
                            Renderer3D::SetOcclusionValidation(false);
                            return std::format("frame {}: the GPU test did not run", frames);
                        }
                    }
                }
                Renderer3D::SetOcclusionValidation(false);
                if (gpu && validated == 0)
                    return "the GPU test was never validated";
                // The material warm-up (Renderer3D::RequestMaterialWarmUp): its two frames draw every mesh - none culled by
                // the frustum or by occlusion, the second with no instancing - and give the same picture; the third culls again.
                {
                    const std::vector<uint8_t> plain = Render(Variant(c, false, 1));
                    const RenderStatistics normal = Renderer::GetStats();
                    RenderCase warm = Variant(c, false, 1);
                    warm.MaterialWarmUp = true;
                    const int largest = MaxDifference(Render(warm), plain);
                    const RenderStatistics first = Renderer::GetStats();
                    Renderer3D::SetMaterialWarmUp(false); // drops the second frame still pending
                    Renderer3D::SetMaterialWarmUp(true);
                    warm.Frames = 2;
                    Render(warm);
                    const RenderStatistics second = Renderer::GetStats();
                    warm.Frames = 3;
                    Render(warm);
                    const RenderStatistics third = Renderer::GetStats();
                    std::printf("       material warm-up: frame 1 drew %u meshes (%u instanced; %u without it, %u culled), frame 2 %u (%u instanced), "
                                "frame 3 culled %u + %u occluded; largest difference %d\n", first.MeshCount, first.InstancedMeshCount, normal.MeshCount,
                                normal.CulledMeshCount, second.MeshCount, second.InstancedMeshCount, third.CulledMeshCount, third.OcclusionCulled, largest);
                    if (first.CulledMeshCount != 0 || first.OcclusionCulled != 0 || first.MeshCount <= normal.MeshCount)
                        return std::format("the warm-up frame culled {} + {} meshes", first.CulledMeshCount, first.OcclusionCulled);
                    if (second.CulledMeshCount != 0 || second.MeshCount != first.MeshCount || second.InstancedMeshCount != 0 || first.InstancedMeshCount == 0)
                        return "the second warm-up frame did not draw every mesh on its own";
                    if (third.CulledMeshCount == 0 || Renderer3D::IsMaterialWarmUpPending())
                        return "the frame after the warm-up did not cull";
                    if (largest > 0)
                        return std::format("the warm-up frame's picture differs by {}", largest);
                }
                // The lamps' clusters too: the same picture as one cluster with every light (320 lights, fewer than 256 touch the view).
                RenderCase plain = Variant(c, false, c.Frames);
                plain.ClusterGrid = { 1, 1, 1 };
                Renderer3D::SetLightClusterValidation(true); // (the GPU build checked against the CPU's every frame)
                const std::vector<uint8_t> clustered = Render(Variant(c, false, c.Frames));
                Renderer3D::SetLightClusterValidation(false);
                const RenderStatistics lights = Renderer::GetStats();
                const std::vector<uint8_t> all = Render(plain);
                const RenderStatistics loop = Renderer::GetStats();
                const int lightError = MaxDifference(clustered, all);
                std::printf("       the last frame: %u lights, %u touch the view, at most %u in a cluster (one cluster: %u, %u dropped); "
                            "largest difference from one cluster with every light %d\n",
                            lights.LocalLights, loop.ClusteredLights, lights.LightClusterMax, loop.LightClusterMax, loop.LightClusterOverflow, lightError);
                std::printf("       light clusters: %u checked against the CPU build, %u differ\n", lights.LightClusterValidated, lights.LightClusterMismatches);
                if (lights.LightClusterMismatches > 0)
                    return std::format("{} light clusters of the GPU build differ from the CPU build", lights.LightClusterMismatches);
                if (Renderer3D::IsGPULightClustersActive() && lights.LightClusterValidated == 0)
                    return "the GPU light cluster build was never validated";
                if (loop.LightClusterOverflow > 0)
                    return "the one-cluster oracle dropped lights: the case needs fewer lights in view";
                if (lightError > 1)
                    return std::format("the clustered lights differ from the plain loop by {}", lightError);
                return culled > 0 && tested > 0 ? "" : "occlusion culling culled nothing";
            };
            cases.push_back(c);
        }
        return cases;
    }

    // ------------------------------------------------------------------ rendering
    // The case's picture as RGBA8, rows top first (empty when the scene could not be built).
    std::vector<uint8_t> Render(const RenderCase& c)
    {
        Ref<Scene> scene = c.Build();
        if (!scene)
            return {};
        scene->OnViewportResize(s_Width, s_Height);

        EditorCamera camera;
        camera.SetViewportSize((float)s_Width, (float)s_Height);
        camera.SetViewState(c.Camera);

        const glm::uvec2 size = Renderer::GetRenderResolution(s_Width, s_Height, scene->GetSettings().RenderScale);
        FramebufferSpecification hdrSpec;
        hdrSpec.Width = size.x;
        hdrSpec.Height = size.y;
        hdrSpec.Attachments = { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RED_INTEGER, FramebufferTextureFormat::Depth };
        Ref<Framebuffer> hdr = Framebuffer::Create(hdrSpec);
        FramebufferSpecification outSpec;
        outSpec.Width = s_Width;
        outSpec.Height = s_Height;
        outSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        Ref<Framebuffer> output = Framebuffer::Create(outSpec);

        // The outlined entities (as the editor collects them) and their meshes' silhouettes.
        std::vector<OutlineEntity> outline;
        auto id = [](Entity e) { return (int)(uint32_t)(entt::entity)e; };
        for (size_t i = 0; i < c.Outline.size(); i++)
            if (Entity e = scene->FindEntityByName(c.Outline[i]))
            {
                outline.push_back({ id(e), i + 1 == c.Outline.size() ? OutlineCategory::Primary : OutlineCategory::Secondary });
                for (Entity child : scene->GetDescendants(e))
                    outline.push_back({ id(child), OutlineCategory::Child });
            }
        if (!c.OutlineHover.empty())
            if (Entity e = scene->FindEntityByName(c.OutlineHover))
                outline.push_back({ id(e), OutlineCategory::None, true });
        if (!outline.empty())
        {
            std::vector<int> ids;
            for (const OutlineEntity& e : outline)
                ids.push_back(e.EntityID);
            Renderer3D::BeginCapture(ids);
        }

        Renderer3D::SetFrustumCulling(!c.NoCullingOrInstancing);
        Renderer3D::SetInstancing(!c.NoCullingOrInstancing);
        Renderer3D::SetFoliageLODDebugView(c.FoliageLODDebug);
        Renderer3D::SetOcclusionCulling(!c.NoOcclusion);
        Renderer3D::SetGPUOcclusion(!c.ReadbackOcclusion);
        if (c.ClusterGrid.x > 0)
            LightClusterGrid::SetRendererDimensions(c.ClusterGrid.x, c.ClusterGrid.y, c.ClusterGrid.z);
        // The frame as the editor and the player draw it: one view's render graph (ViewFrame) - the scene's passes
        // recorded while it draws, then temporal AA (when on), post-processing and the selection outline.
        ViewFrame frame("Render test");
        const glm::vec4 clear = scene->GetClearColor();
        ViewFrame::Desc desc;
        desc.SceneTarget = hdr;
        desc.ClearColor = { std::pow(clear.r, 2.2f), std::pow(clear.g, 2.2f), std::pow(clear.b, 2.2f), 1.0f };
        desc.ClearEntityIDs = true;
        desc.TemporalAA = c.TemporalAA || scene->GetSettings().Post.TemporalAA;
        desc.OutputSize = { s_Width, s_Height };
        PostProcessSettings post = Renderer3D::DebugViewUsesPostProcessing(c.Options.DebugView) ? scene->GetSettings().Post : PostProcessSettings::Neutral();
        post.TemporalAA = desc.TemporalAA;
        if (c.MaterialWarmUp)
            Renderer3D::RequestMaterialWarmUp();
        for (int f = 0; f < std::max(1, c.Frames); f++)
        {
            if (c.Animate)
                c.Animate(*scene, f);
            if (c.CameraPath)
                camera.SetViewState(c.CameraPath(f));
            Renderer::ResetStats();
            frame.BeginRecording(desc);
            scene->OnRenderEditor(camera, c.Options);
            frame.EndRecording();
            Renderer3D::EndCapture();
            RenderGraph& graph = frame.GetGraph();
            const RenderGraphResource out = graph.Import("Output", output);
            ViewFrame::PostDesc postDesc;
            postDesc.Projection = camera.GetProjection();
            postDesc.OutputWidth = s_Width;
            postDesc.OutputHeight = s_Height;
            postDesc.DeltaTime = 1.0f / 60.0f;
            frame.AddPostProcessing(postDesc, post, out);
            if (!outline.empty())
            {
                struct OutlineData
                {
                    const std::vector<OutlineEntity>* Entities;
                    glm::mat4 ViewProjection;
                    glm::uvec2 IDSize;
                    RenderGraphResource Scene, Output;
                };
                const OutlineData d{ &outline, scene->GetLastProjection() * scene->GetLastView(), size, frame.GetSceneTarget(), out };
                graph.AddPass(
                    "Selection outline",
                    [&](RenderGraphBuilder& b) {
                    b.Read(d.Scene);
                    b.ReadWrite(d.Output);
                },
                    [d](RenderGraphContext& ctx) {
                    SelectionOutlineInput selection;
                    selection.EntityIDTexture = ctx.GetTexture(d.Scene, 1);
                    selection.IDWidth = d.IDSize.x;
                    selection.IDHeight = d.IDSize.y;
                    selection.Width = s_Width;
                    selection.Height = s_Height;
                    selection.ViewProjection = d.ViewProjection;
                    selection.Entities = *d.Entities;
                    selection.Silhouettes = &Renderer3D::GetCapturedDraws();
                    ctx.BindTarget(d.Output);
                    SelectionOutline::Render(selection, SelectionOutlineSettings());
                });
            }
            if (!frame.Execute())
                return {};
        }
        Renderer3D::SetFrustumCulling(true);
        Renderer3D::SetInstancing(true);
        Renderer3D::SetFoliageLODDebugView(false);
        Renderer3D::SetOcclusionCulling(true);
        Renderer3D::SetGPUOcclusion(true);
        LightClusterGrid::SetRendererDimensions(LightClusterGrid::DefaultTilesX, LightClusterGrid::DefaultTilesY, LightClusterGrid::DefaultSlices);

        std::vector<uint8_t> pixels = output->ReadColorPixels(0); // bottom row first
        std::vector<uint8_t> flipped(pixels.size());
        const size_t row = (size_t)s_Width * 4;
        for (uint32_t y = 0; y < s_Height && pixels.size() == row * s_Height; y++)
            std::memcpy(&flipped[(size_t)y * row], &pixels[(size_t)(s_Height - 1 - y) * row], row);
        for (size_t i = 3; i < flipped.size(); i += 4)
            flipped[i] = 255;
        return flipped;
    }

    bool Contains(const std::string& text, const std::string& part) { return part.empty() || text.find(part) != std::string::npos; }

    // One case's outcome, for the report.
    struct CaseResult
    {
        std::string Name, Reference, Status, Error; // Status: "ok", "failed", "error", "updated"
        double DifferentPercent = 0.0, MeanDelta = 0.0;
        uint64_t DifferentPixels = 0;
        int MaxDelta = 0;
        std::vector<std::string> Files;            // the pictures written for it (file names in the output folder)
    };

    std::string JsonString(const std::string& text)
    {
        std::string out = "\"";
        for (char c : text)
        {
            if (c == '"' || c == '\\') { out += '\\'; out += c; }
            else if ((unsigned char)c < 0x20) out += std::format("\\u{:04x}", (int)(unsigned char)c);
            else out += c;
        }
        return out + "\"";
    }

    // reference | new | difference side by side, RGBA8 (3 * width x height).
    std::vector<uint8_t> SideBySide(const std::vector<uint8_t>& expected, const std::vector<uint8_t>& actual, const std::vector<uint8_t>& diff)
    {
        const size_t row = (size_t)s_Width * 4;
        std::vector<uint8_t> out(row * 3 * s_Height, 0);
        const std::vector<uint8_t>* parts[3] = { &expected, &actual, &diff };
        for (uint32_t y = 0; y < s_Height; y++)
            for (size_t p = 0; p < 3; p++)
                if (parts[p]->size() == row * s_Height)
                    std::memcpy(&out[(size_t)y * row * 3 + p * row], &(*parts[p])[(size_t)y * row], row);
        return out;
    }

    void WriteReport(const fs::path& outDir, const std::vector<CaseResult>& results, int threshold, double maxPercent, bool update)
    {
        const GraphicsContextInfo& gl = GraphicsContext::GetInfo();
        int failed = 0;
        for (const CaseResult& r : results)
            failed += r.Status == "failed" || r.Status == "error";

        std::string json = "{\n";
        json += std::format("  \"Mode\": {},\n  \"Threshold\": {},\n  \"MaxPercent\": {},\n  \"Size\": [{}, {}],\n", JsonString(update ? "update" : "compare"),
                            threshold, maxPercent, s_Width, s_Height);
        json += std::format("  \"GL\": {{ \"Vendor\": {}, \"Renderer\": {}, \"Version\": {} }},\n", JsonString(gl.Vendor), JsonString(gl.Renderer),
                            JsonString(gl.Version));
        json += std::format("  \"Checked\": {},\n  \"Failed\": {},\n  \"Cases\": [\n", results.size(), failed);
        for (size_t i = 0; i < results.size(); i++)
        {
            const CaseResult& r = results[i];
            std::string files;
            for (const std::string& f : r.Files)
                files += (files.empty() ? "" : ", ") + JsonString(f);
            json += std::format("    {{ \"Name\": {}, \"Reference\": {}, \"Status\": {}, \"DifferentPercent\": {:.4f}, \"DifferentPixels\": {}, "
                                "\"MaxDelta\": {}, \"MeanDelta\": {:.4f}, \"Error\": {}, \"Files\": [{}] }}{}\n",
                                JsonString(r.Name), JsonString(r.Reference), JsonString(r.Status), r.DifferentPercent, r.DifferentPixels, r.MaxDelta,
                                r.MeanDelta, JsonString(r.Error), files, i + 1 < results.size() ? "," : "");
        }
        json += "  ]\n}\n";
        std::FILE* f = std::fopen((outDir / "report.json").string().c_str(), "wb");
        if (f)
        {
            std::fwrite(json.data(), 1, json.size(), f);
            std::fclose(f);
        }

        std::string md = std::format("### Rendering regression test: {} cases, {} failures\n\n", results.size(), failed);
        md += std::format("GL: {} / {} / {}. Threshold: channel difference > {}, allowed {:.2f}% of the pixels, {}x{}.\n\n", gl.Vendor, gl.Renderer, gl.Version,
                          threshold, maxPercent, s_Width, s_Height);
        md += "| Case | Result | Differing pixels | Largest difference | Average difference |\n|---|---|---:|---:|---:|\n";
        for (const CaseResult& r : results)
        {
            const char* status = r.Status == "ok" ? "OK" : r.Status == "updated" ? "updated" : "**FAILED**";
            md += std::format("| {} | {} | {:.3f}% | {} | {:.3f} |\n", r.Name, r.Error.empty() ? std::string(status) : std::string(status) + ": " + r.Error,
                              r.DifferentPercent, r.MaxDelta, r.MeanDelta);
        }
        if (failed > 0)
            md += "\nThe difference pictures (`<case>.compare.png`: reference | new | difference) are in the artifacts.\n";
        f = std::fopen((outDir / "summary.md").string().c_str(), "wb");
        if (f)
        {
            std::fwrite(md.data(), 1, md.size(), f);
            std::fclose(f);
        }
    }

    // A window to own the GL context (no ImGui, nothing drawn into it).
    class RenderTestApp : public Application
    {
    public:
        explicit RenderTestApp(const ApplicationSpecification& spec) : Application(spec) {}
    };

}

int main(int argc, char** argv)
{
    bool update = false, list = false, saveAll = false;
    std::string filter;
    fs::path outDir = ZAMIN_RENDER_TEST_OUTPUT;
    fs::path referenceDir = fs::path(ZAMIN_SOURCE_DIR) / "Tests" / "Reference";
    int threshold = 8;
    double maxPercent = 0.5;
    for (int i = 1; i < argc; i++)
    {
        std::string arg = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (arg == "--update") update = true;
        else if (arg == "--list") list = true;
        else if (arg == "--filter") filter = next();
        else if (arg == "--out") outDir = next();
        else if (arg == "--reference") referenceDir = next();
        else if (arg == "--threshold") threshold = std::atoi(next().c_str());
        else if (arg == "--max-percent") maxPercent = std::atof(next().c_str());
        else if (arg == "--save-all") saveAll = true;
        else
        {
            std::printf("Unknown argument: %s\n"
                        "Usage: ZaminRenderTests [--update] [--filter text] [--list] [--out folder] [--reference folder]\n"
                        "                              [--threshold 0..255] [--max-percent percent] [--save-all]\n", arg.c_str());
            return 2;
        }
    }

    if (saveAll)
        s_ExtraOutput = outDir;
    std::vector<RenderCase> cases = MakeCases();
    if (list)
    {
        for (const RenderCase& c : cases)
            std::printf("%-16s %s%s\n", c.Name.c_str(), c.Description.c_str(),
                        c.Reference.empty() ? "" : (" (reference: " + c.Reference + ")").c_str());
        return 0;
    }

    ApplicationSpecification spec;
    spec.Name = "Zamin Render Tests";
    spec.EnableImGui = false;
    spec.Window.Width = 640;
    spec.Window.Height = 360;
    spec.Window.VSync = false;
    spec.CommandLineArgs = { argc, argv };
    auto* app = new RenderTestApp(spec);

    std::error_code ec;
    fs::create_directories(outDir, ec);
    if (update)
        fs::create_directories(referenceDir, ec);
    const GraphicsContextInfo& gl = GraphicsContext::GetInfo();
    std::printf("GL: %s / %s / %s\n", gl.Vendor.c_str(), gl.Renderer.c_str(), gl.Version.c_str());

    int failed = 0, checked = 0;
    std::vector<CaseResult> results;
    for (const RenderCase& c : cases)
    {
        if (!Contains(c.Name, filter))
            continue;
        // The previous run's pictures of this case: an output folder (a CI artefact) only shows this run's.
        for (const char* suffix : { ".png", ".diff.png", ".compare.png" })
            fs::remove(outDir / (c.Name + suffix), ec);
        checked++;
        CaseResult& result = results.emplace_back();
        result.Name = c.Name;
        result.Reference = c.Reference.empty() ? c.Name : c.Reference;
        auto write = [&](const std::string& file, uint32_t width, const std::vector<uint8_t>& rgba) {
            if (rgba.size() == (size_t)width * s_Height * 4 && Image::WritePNG((outDir / file).string(), width, s_Height, 4, rgba.data()))
                result.Files.push_back(file);
        };
        std::vector<uint8_t> pixels = Render(c);
        if (pixels.empty())
        {
            std::printf("[FAIL] %-16s the scene was not set up\n", c.Name.c_str());
            result.Status = "error";
            result.Error = "the scene could not be prepared";
            failed++;
            continue;
        }
        if (c.Check)
            if (const std::string problem = c.Check(c, pixels); !problem.empty())
            {
                std::printf("[FAIL] %-16s %s\n", c.Name.c_str(), problem.c_str());
                write(c.Name + ".png", s_Width, pixels);
                result.Status = "failed";
                result.Error = problem;
                failed++;
                continue;
            }
        const std::string referenceName = result.Reference;
        const fs::path reference = referenceDir / (referenceName + ".png");
        if (update && c.Reference.empty())
        {
            if (Image::WritePNG(reference.string(), s_Width, s_Height, 4, pixels.data()))
            {
                std::printf("[NEW] %-16s reference written: %s\n", c.Name.c_str(), reference.string().c_str());
                result.Status = "updated";
            }
            else
            {
                std::printf("[FAIL] %-16s reference not written: %s\n", c.Name.c_str(), reference.string().c_str());
                result.Status = "error";
                result.Error = "the reference could not be written";
                failed++;
            }
            continue;
        }

        ImageData expected;
        std::string error;
        if (!Image::Load(reference.string(), expected, 4, false, &error))
        {
            std::printf("[FAIL] %-16s no reference or it could not be read (%s): %s - create it with '--update'\n", c.Name.c_str(),
                        error.c_str(), reference.string().c_str());
            write(c.Name + ".png", s_Width, pixels);
            result.Status = "error";
            result.Error = "the reference is missing or could not be read";
            failed++;
            continue;
        }
        if (expected.Width != s_Width || expected.Height != s_Height)
        {
            std::printf("[FAIL] %-16s reference size %ux%u, expected %ux%u\n", c.Name.c_str(), expected.Width, expected.Height,
                        s_Width, s_Height);
            write(c.Name + ".png", s_Width, pixels);
            result.Status = "error";
            result.Error = std::format("the reference is {}x{}", expected.Width, expected.Height);
            failed++;
            continue;
        }

        ImageDiff diff = Image::Compare(expected.Pixels, pixels, s_Width, s_Height, threshold, true);
        const bool ok = diff.GetDifferentPercent() <= maxPercent;
        std::printf("[%s] %-16s differing pixels %.3f%% (%llu), largest difference %d, average %.3f\n", ok ? "OK" : "FAIL", c.Name.c_str(),
                    diff.GetDifferentPercent(), (unsigned long long)diff.DifferentPixels, diff.MaxDelta, diff.MeanDelta);
        result.Status = ok ? "ok" : "failed";
        result.DifferentPercent = diff.GetDifferentPercent();
        result.DifferentPixels = diff.DifferentPixels;
        result.MaxDelta = diff.MaxDelta;
        result.MeanDelta = diff.MeanDelta;
        if (!ok)
            failed++;
        if (!ok || saveAll)
        {
            write(c.Name + ".png", s_Width, pixels);
            write(c.Name + ".diff.png", s_Width, diff.DiffPixels);
            write(c.Name + ".compare.png", s_Width * 3, SideBySide(expected.Pixels, pixels, diff.DiffPixels));
            if (!ok)
                std::printf("       new image: %s\n       difference: %s\n       comparison (reference | new | difference): %s\n",
                            (outDir / (c.Name + ".png")).string().c_str(), (outDir / (c.Name + ".diff.png")).string().c_str(),
                            (outDir / (c.Name + ".compare.png")).string().c_str());
        }
    }

    WriteReport(outDir, results, threshold, maxPercent, update);
    delete app;
    if (update)
        std::printf("\n%d references updated, %d failures\n", checked, failed);
    else
        std::printf("\n%d render cases, %d failures (threshold: channel difference > %d, allowed %.2f%% of the pixels)\n", checked, failed, threshold,
                    maxPercent);
    return failed == 0 ? 0 : 1;
}
