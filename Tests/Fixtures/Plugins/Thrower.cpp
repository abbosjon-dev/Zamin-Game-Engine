// A test plugin whose startup throws after it registered a system: refused, nothing stays registered.
#include <Zamin/Plugin/PluginAPI.h>
#include <stdexcept>

static void Nothing(Zamin::Scene&, float, void*) {}
static bool Startup(Zamin::PluginContext& plugin)
{
    plugin.RegisterSystem({ "Thrower.Nothing", &Nothing });
    throw std::runtime_error("the thrower plugin refuses to start");
}
static void Shutdown(Zamin::PluginContext&) {}
ZM_PLUGIN(Startup, Shutdown)
