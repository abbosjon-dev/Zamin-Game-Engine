// Night City: the large-scene stress sample (docs/Rendering.md#clustered-lights-and-occlusion-culling). The director
// builds the city when the game starts (CityLayout.h: ~2 000 lights, ~2 500 meshes) and flickers some lamps; the camera
// flies through the streets on its own. Keys: Space - stop / go on, O - occlusion culling off / on, L - the light
// cluster heatmap, B - the occlusion boxes (red: hidden, green: tested and drawn), H - the lamps' shadows off / on (the
// renderer's budget shadows the closest lights; static: each one's tiles are drawn once).
#include "CityLayout.h"

using namespace Zamin;

class CityDirector : public ScriptableEntity
{
public:
    int Blocks = 16;
    int MaxLights = 2048;
    int Seed = 7;
    float Flicker = 0.25f; // how much a flickering lamp dims (0 .. 1)
    bool Shadows = true;   // the lamps and neon spots cast shadows

    void OnCreate() override
    {
        NightCity::CityOptions options;
        options.Blocks = std::clamp(Blocks, 4, 48);
        options.MaxLights = std::clamp(MaxLights, 0, int(Renderer3D::MaxLocalLights));
        options.Seed = uint32_t(Seed);
        options.Shadows = Shadows;
        const NightCity::CityStats stats = NightCity::BuildCity(GetScene(), options);
        ZM_INFO("Night City: {} buildings, {} props, {} street lamps, {} neon spots", stats.Buildings, stats.Props, stats.PointLights, stats.SpotLights);
        ZM_INFO("Night City: Space stop / go on, O occlusion culling, L light cluster heatmap, B occlusion boxes, H lamp shadows (numbers: the editor's Render "
                "Graph and Statistics windows)");
        for (auto e : GetScene().GetAllEntitiesWith<PointLightComponent>())
            m_Lamps.push_back({ Entity(e, &GetScene()), GetScene().GetRegistry().get<PointLightComponent>(e).Intensity });
    }

    void OnUpdate(Timestep ts) override
    {
        if (Input::IsKeyJustPressed(Key::O))
        {
            Renderer3D::SetOcclusionCulling(!Renderer3D::IsOcclusionCullingEnabled());
            ZM_INFO("Occlusion culling {}", Renderer3D::IsOcclusionCullingEnabled() ? "on" : "off");
        }
        if (Input::IsKeyJustPressed(Key::L))
            Renderer3D::SetLightClusterOverlay(!Renderer3D::IsLightClusterOverlay());
        if (Input::IsKeyJustPressed(Key::B))
            Renderer3D::SetOcclusionOverlay(!Renderer3D::IsOcclusionOverlay());
        if (Input::IsKeyJustPressed(Key::H))
        {
            Shadows = !Shadows;
            for (auto e : GetScene().GetAllEntitiesWith<PointLightComponent>())
                GetScene().GetRegistry().get<PointLightComponent>(e).CastShadows = Shadows;
            for (auto e : GetScene().GetAllEntitiesWith<SpotLightComponent>())
                GetScene().GetRegistry().get<SpotLightComponent>(e).CastShadows = Shadows;
            ZM_INFO("Lamp shadows {}", Shadows ? "on" : "off");
        }
        // A few lamps flicker: every lamp gets a slow wobble of its own, one in sixteen a fast one.
        m_Time += ts;
        for (size_t i = 0; i < m_Lamps.size(); i++)
        {
            Lamp& lamp = m_Lamps[i];
            if (!lamp.Light)
                continue;
            const float speed = i % 16 == 0 ? 23.0f : 1.3f;
            const float wave = 0.5f + 0.5f * std::sin(m_Time * speed + float(i) * 1.7f);
            lamp.Light.GetComponent<PointLightComponent>().Intensity = lamp.Intensity * (1.0f - Flicker * wave);
        }
    }

private:
    struct Lamp
    {
        Entity Light;
        float Intensity = 0.0f;
    };
    std::vector<Lamp> m_Lamps;
    float m_Time = 0.0f;
};
ZM_REGISTER_SCRIPT(CityDirector, ZM_FIELD(CityDirector, Blocks).Label("Blocks").Tooltip("City blocks per side"),
                   ZM_FIELD(CityDirector, MaxLights).Label("Lights").Tooltip("Street lamps and neon spots at most"),
                   ZM_FIELD(CityDirector, Seed).Tooltip("Another number, another city"),
                   ZM_FIELD(CityDirector, Flicker).Tooltip("How much a flickering lamp dims (0 .. 1)"),
                   ZM_FIELD(CityDirector, Shadows).Tooltip("The lamps and neon spots cast shadows (the closest within the scene's budget)"))

// The camera's fly-through along the streets (CityLayout.h: sharp turns at the crossings, then it starts over).
class CityFlythrough : public ScriptableEntity
{
public:
    int Blocks = 16; // the director's
    float Speed = 20.0f;

    void OnUpdate(Timestep ts) override
    {
        if (Input::IsKeyJustPressed(Key::Space))
            m_Paused = !m_Paused;
        if (!m_Paused)
            m_Time += ts;
        NightCity::CityOptions options;
        options.Blocks = std::clamp(Blocks, 4, 48);
        const NightCity::CityCameraPose pose = NightCity::CityCameraAt(options, m_Time, Speed);
        Transform().Translation = pose.Position;
        Transform().Rotation = { pose.Pitch, pose.Yaw, 0.0f };
    }

private:
    float m_Time = 0.0f;
    bool m_Paused = false;
};
ZM_REGISTER_SCRIPT(CityFlythrough, ZM_FIELD(CityFlythrough, Blocks).Tooltip("The director's city size"),
                   ZM_FIELD(CityFlythrough, Speed).Tooltip("Metres a second"))
