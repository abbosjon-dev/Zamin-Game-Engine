// The crash / recovery test's script (Tests/crash_recovery_test.py): a game's C++ code that fails during Play.
// CRASH_PROBE=<segv | throw | abort> (the editor's environment) chooses how, CRASH_PROBE_FRAME=<n> when (30): an
// invalid write, a C++ exception out of OnUpdate, or abort(). Until then it moves its entity along X, so a scene
// that kept the game's state would show it.
#include <Zamin/Zamin.h>

#include <cstdlib>
#include <stdexcept>
#include <string_view>

using namespace Zamin;

class CrashProbe : public ScriptableEntity
{
public:
    float Speed = 3.0f;

    void OnCreate() override
    {
        const char* frame = std::getenv("CRASH_PROBE_FRAME");
        m_At = frame ? std::atoi(frame) : 30;
        ZM_INFO("CrashProbe: Play started, mode '{}' at frame {}", Mode(), m_At);
    }

    void OnUpdate(Timestep ts) override
    {
        GetComponent<TransformComponent>().Translation.x += Speed * ts;
        if (++m_Frames != m_At)
            return;
        const std::string_view mode = Mode();
        ZM_WARN("CrashProbe: failing now ({}), frame {}", mode, m_Frames);
        if (mode == "segv")
        {
            volatile int* volatile invalid = reinterpret_cast<volatile int*>((uintptr_t)16);
            *invalid = 1;
        }
        else if (mode == "throw")
            throw std::runtime_error("CrashProbe: the game's code threw on purpose");
        else if (mode == "abort")
            std::abort();
    }

private:
    static std::string_view Mode()
    {
        const char* mode = std::getenv("CRASH_PROBE");
        return mode ? std::string_view(mode) : std::string_view("none");
    }
    int m_Frames = 0, m_At = 30;
};

ZM_REGISTER_SCRIPT(CrashProbe, ZM_FIELD(CrashProbe, Speed))
