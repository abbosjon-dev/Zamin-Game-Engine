// Spinner - the sample runtime plugin (docs/Plugins.md). It adds:
//   - the component "Spinner.Spin" (Speed in degrees a second, Axis, Enabled) - plain data on the entity;
//   - the system "Spinner.Rotate": every frame of the game it turns the entities that have a Spin;
//   - the function library "SpinnerMath" for Visual Script graphs (SpinnerMath.TurnsToDegrees, SpinnerMath.SpinnerCount).
// It is loaded by the editor and by the game ("Editor" and "Runtime" in Spinner.zplugin), so an export bundles it.
#include <Zamin/Plugin/PluginAPI.h>
#include <Zamin/Scene/Components.h>
#include <Zamin/Scene/Scene.h>
#include <Zamin/Core/Log.h>

#include <glm/gtc/constants.hpp>

#include <string>

// The tests build a second version of the same source (another default speed) to check that a reload picks up a
// rebuilt library.
#ifndef SPINNER_DEFAULT_SPEED
    #define SPINNER_DEFAULT_SPEED 90.0f
#endif
#ifndef SPINNER_BUILD
    #define SPINNER_BUILD "1"
#endif

namespace {
    using namespace Zamin;

    // How many entities the last frame turned (the graph function SpinnerMath.SpinnerCount reads it).
    int s_Spinning = 0;
    bool s_Announced = false;

    void Rotate(Scene& scene, float deltaTime, void*)
    {
        int spinning = 0;
        auto view = scene.GetAllEntitiesWith<PluginComponentsComponent, TransformComponent>();
        for (auto e : view)
        {
            const PluginComponentData* spin = view.get<PluginComponentsComponent>(e).Find("Spinner.Spin");
            if (!spin || !spin->Get<bool>("Enabled", true))
                continue;
            glm::vec3 axis = spin->Get<glm::vec3>("Axis", glm::vec3(0.0f, 1.0f, 0.0f));
            if (glm::dot(axis, axis) < 1e-8f)
                continue;
            axis = glm::normalize(axis);
            const float radians = glm::radians(spin->Get<float>("Speed", SPINNER_DEFAULT_SPEED)) * deltaTime;
            view.get<TransformComponent>(e).Rotation += axis * radians;
            ++spinning;
        }
        s_Spinning = spinning;
        if (!s_Announced && spinning > 0)
        {
            // One line for the tests and the user: the plugin's system runs in this scene.
            ZM_INFO("Spinner: turning {} entities (build {})", spinning, SPINNER_BUILD);
            s_Announced = true;
        }
    }

    float TurnsToDegrees(float turns) { return turns * 360.0f; }
    int SpinnerCount() { return s_Spinning; }

    bool Startup(PluginContext& plugin)
    {
        s_Announced = false;
        s_Spinning = 0;
        PluginComponentType spin("Spinner.Spin", "Spin", "Turns the entity around an axis while the game runs");
        spin.Field("Speed", SPINNER_DEFAULT_SPEED, "Degrees a second").Last().Range(-720.0f, 720.0f);
        spin.Field("Axis", glm::vec3(0.0f, 1.0f, 0.0f), "The axis it turns around (local)");
        spin.Field("Enabled", true);
        if (!plugin.RegisterComponent(std::move(spin)))
            return false;
        if (!plugin.RegisterSystem({ "Spinner.Rotate", &Rotate }))
            return false;
        if (!plugin.RegisterFunctions("SpinnerMath",
                                      { ZM_PURE_FUNCTION(TurnsToDegrees, "Turns").Tooltip("Turns to degrees (x 360)"),
                                        ZM_PURE_FUNCTION(SpinnerCount).Tooltip("Entities the Spinner plugin turned last frame") }))
            return false;
        ZM_INFO("Spinner {} started (build {}, {} the editor)", plugin.GetVersion(), SPINNER_BUILD, plugin.IsEditor() ? "in" : "outside");
        return true;
    }

    void Shutdown(PluginContext&)
    {
        s_Spinning = 0;
        ZM_INFO("Spinner stopped");
    }
}

ZM_PLUGIN(Startup, Shutdown)
