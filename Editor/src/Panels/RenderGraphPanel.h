#pragma once
// The Render Graph window (docs/Rendering.md#the-render-graph): every frame graph the editor ran (the viewport, the extra
// scene views, the post-processing of previews) with its passes in execution order - what each reads and writes, its GPU
// and CPU time, the culled ones - and its targets with their size, format, lifetime and the pooled framebuffer they share
// (aliasing), plus the intermediate target viewer: any target's attachment (colour, depth, entity IDs, motion vectors) as
// the pass that last wrote it left it.
namespace Zamin {
    bool* RenderGraphPanelOpen();
    void DrawRenderGraphPanel();
}
