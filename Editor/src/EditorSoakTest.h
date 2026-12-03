#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Zamin {

    // The editor's long-session soak (ZAMIN_EDITOR_SOAK=<seconds>, EditorSoakTest.cpp, Tests/soak.py --editor): the
    // same cycle of work again and again until the time is up - windows opened and closed, edits with undo / redo,
    // Play / Stop, a real click on the toolbar's Play button by the test (the "external" step), a script module hot
    // reload, an asset reimport, the world's cells unloaded and loaded, a save and an autosave - with a soak sample
    // (SoakRecorder) after every cycle.
    struct EditorSoakStep
    {
        std::string Name;
        std::function<void()> Begin;
        std::function<void()> End;
        std::function<bool()> Done; // (optional) ends the step before its frames are over
        int Frames = 3;
        double TimeoutSeconds = 0;  // (with Done) the longest it waits
    };

    struct EditorSoakTest
    {
        double Seconds = 0;          // how long the soak runs
        int PlayFrames = 120;        // frames of each Play
        bool External = false;       // ZAMIN_EDITOR_SOAK_EXTERNAL=1: the test clicks Play / Stop itself each cycle
        double ExternalTimeout = 20; // ZAMIN_EDITOR_SOAK_EXTERNAL=<seconds> (more than 1): how long the step waits for them
        std::vector<EditorSoakStep> Steps;
        size_t Current = 0;
        int Frame = -1;
        std::chrono::steady_clock::time_point Start, StepStart;
        uint64_t Cycles = 0, Plays = 0, ExternalPlays = 0, ExternalMissed = 0, Reloads = 0, Reimports = 0, WorldCycles = 0, Saves = 0;
        uint64_t Undos = 0, Redos = 0, Edits = 0;
        bool SawExternalPlay = false;
        std::string EditTarget;      // the entity the edits move and duplicate
        std::filesystem::path ReimportFile;
        std::vector<std::filesystem::path> OtherScenes; // the "scene" step opens the next of them, then the soak's own
        std::filesystem::path HomeScene;
        size_t NextScene = 0;
        std::string Prefab;                              // the "prefab" step's prefab (relative to Assets)
        std::filesystem::path CodeFile, GraphFile;       // the "code" / "graph" steps' files
        uint64_t SceneSwitches = 0, PrefabStages = 0, PanelOpens = 0, SceneReloads = 0;
        std::vector<std::pair<bool*, bool>> SavedFlags;
        std::vector<bool> SavedViews; // the extra scene views' open state before the "panels" step
        bool Finished = false;
    };

}
