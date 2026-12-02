#pragma once

#include <string>
#include <vector>

namespace Zamin {

    // The state of a running content script (EditorContentScript.cpp, ZAMIN_EDITOR_SCRIPT).
    struct EditorContentScript
    {
        std::vector<std::string> Lines;
        size_t Next = 0;
        int Wait = 30;      // frames before the first step (the scene opens, atlases rebuild)
        int Failures = 0, Steps = 0;
    };

}
