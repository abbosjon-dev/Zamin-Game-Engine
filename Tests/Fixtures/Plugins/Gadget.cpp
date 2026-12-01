// A test plugin (Tests/PluginLoadTests.cpp) that depends on Spinner and registers through the static macros a game module
// uses - a script class (ZM_REGISTER_SCRIPT) and a function library (ZM_REGISTER_FUNCTIONS) - plus a component through
// its context: the plugin manager stages the static registrations and removes them with the plugin.
#include <Zamin/Plugin/PluginAPI.h>
#include <Zamin/Scripting/ScriptEngine.h>
#include <Zamin/Scripting/ScriptableEntity.h>

class GadgetProbe : public Zamin::ScriptableEntity
{
public:
    float Charge = 3.5f;
};
ZM_REGISTER_SCRIPT(GadgetProbe, ZM_FIELD(GadgetProbe, Charge))

static float Twice(float x) { return x * 2.0f; }
ZM_REGISTER_FUNCTIONS(GadgetMath, ZM_PURE_FUNCTION(Twice, "X"))

static bool Startup(Zamin::PluginContext& plugin)
{
    return plugin.RegisterComponent(Zamin::PluginComponentType("Gadget.Battery", "Battery").Field("Charge", 1.0f).Field("Label", std::string("AA")));
}
static void Shutdown(Zamin::PluginContext&) {}
ZM_PLUGIN(Startup, Shutdown)
