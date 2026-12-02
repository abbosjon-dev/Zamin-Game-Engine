#pragma once
#include <Zamin/Core/Base.h>
#include <Zamin/Core/UUID.h>
#include <glm/glm.hpp>
#include <vector>
// The World panel (world partition v2, docs/Terrain.md#world-partition-v2): the project's .zworld as a grid of cells
// in the editor. Edit mode: load / unload cells into the edit scene (all, around the camera, one by one), assign the
// selection or every anchor root to the cells their positions fall in (a scene becomes a world), save the changed
// cells (each file atomically; members that moved migrate), the cell overlay in the viewport. Play: every cell's
// runtime stage, priority and measured memory, the streaming sources and the budgets.
namespace Zamin {
    class Scene;
    class SceneManager;
    class WorldPartition;
    struct WorldPanelContext
    {
        Ref<Scene> EditScene;
        bool EditMode = true;
        glm::vec3 Camera{ 0 };
        std::vector<UUID> Selection;
        SceneManager* Runtime = nullptr;
    };
    struct WorldPanelResult
    {
        bool SceneChanged = false;   // cells were loaded / unloaded / assigned: a new undo baseline
        bool ProjectChanged = false; // the project's StreamingWorld was set: the .zproject is written
    };
    bool* WorldPartitionPanelOpen();
    // Editor shutdown, while the GL context lives: the edit scene's HLOD preview batch is released.
    void ShutdownWorldPartitionPanel();
    WorldPanelResult DrawWorldPartitionPanel(const WorldPanelContext& context);
    // The edit scene's partition (open while the panel has a world): SaveScene writes its changed cells and the
    // anchor without them, Play starts from a copy without them (the runtime streams them).
    WorldPartition& EditorWorldPartition();
    // The cell grid over the viewport (between Renderer2D::BeginScene / EndScene of the editor's overlay).
    void DrawWorldCellOverlay(SceneManager* runtime);
}
