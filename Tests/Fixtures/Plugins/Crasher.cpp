// A test plugin whose startup crashes (a write through a null pointer) after it registered a component: the plugin
// manager catches the signal, drops the registration and keeps the host running (Tests/PluginLoadTests.cpp).
#include <Zamin/Plugin/PluginAPI.h>

namespace {
    int* volatile s_Nowhere = nullptr;
}
static bool Startup(Zamin::PluginContext& plugin)
{
    plugin.RegisterComponent(Zamin::PluginComponentType("Crasher.Thing").Field("Value", 1));
    *s_Nowhere = 42;
    return true;
}
static void Shutdown(Zamin::PluginContext&) {}
ZM_PLUGIN(Startup, Shutdown)
