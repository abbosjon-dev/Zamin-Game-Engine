// A test plugin that registers names Spinner owns already - its component type through the context and the graph
// library SpinnerMath through the static macro. It is refused, and closing it must not remove Spinner's SpinnerMath
// from the live registry (its registrar's destructor runs into a throwaway stage).
#include <Zamin/Plugin/PluginAPI.h>
#include <Zamin/Scripting/ScriptEngine.h>

static float Half(float x) { return x * 0.5f; }
ZM_REGISTER_FUNCTIONS(SpinnerMath, ZM_PURE_FUNCTION(Half, "X"))

static bool Startup(Zamin::PluginContext& plugin)
{
    // The context refuses a taken name at once; a type that is new here passes and is dropped with the plugin.
    plugin.RegisterComponent(Zamin::PluginComponentType("Clash.Own").Field("Value", 1));
    plugin.RegisterComponent(Zamin::PluginComponentType("Spinner.Spin").Field("Speed", 1.0f));
    return true;
}
static void Shutdown(Zamin::PluginContext&) {}
ZM_PLUGIN(Startup, Shutdown)
