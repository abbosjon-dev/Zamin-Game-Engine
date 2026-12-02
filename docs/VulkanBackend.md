# Zamin Engine: a Vulkan backend behind the render graph (design note)

Status: **design only** - nothing of this is implemented. The renderer is OpenGL 4.1 core; since P4 v1 every view's
frame runs as a render graph ([Rendering.md](Rendering.md#the-render-graph)). This note records how a Vulkan backend
would sit behind that graph, so the graph's API does not grow anything a second backend could not do.

## What the graph already gives a second backend

- **Declared accesses.** Every pass says which targets it reads, writes or blends into (`RenderGraphBuilder::Read`,
  `Write`, `ReadWrite`). That is the information Vulkan needs for image layout transitions and pipeline barriers; the GL
  backend ignores it (GL synchronizes implicitly) but checks it (`RenderGraphContext` reports a pass that uses a target it
  did not declare).
- **A compiled order and lifetimes.** `RenderGraph::Compile` produces the execution order, the culled passes and the first
  / last use of every transient target. Barriers go between a writer and its next reader in that order; an image's
  memory is free after its last use (aliasing - the GL backend already shares framebuffers between targets whose
  lifetimes do not overlap).
- **Transient targets by description.** `RenderGraphTargetDesc` (size and attachment formats) is all a pooled image needs;
  no pass creates its own targets.
- **Imported resources.** History targets (temporal AA, auto exposure), the shadow atlas and the view's output are imported
  with `Import`; their state at the start and end of the graph is the backend's to track.

## Mapping

| Graph concept | OpenGL (today) | Vulkan |
|---|---|---|
| transient target | pooled `Framebuffer` (`RenderTargetPool`) | `VkImage` from a per-frame transient heap; aliased targets placed at the same offset of one `VkDeviceMemory` block |
| pass | callback with `RenderGraphContext` | the same callback recording into a `VkCommandBuffer`; a pass with colour / depth writes becomes a dynamic-rendering scope (`vkCmdBeginRendering`) |
| Read / Write / ReadWrite | nothing (checked only) | image layout + `VkImageMemoryBarrier2` before the pass: `SHADER_READ_ONLY_OPTIMAL` for reads, `COLOR/DEPTH_ATTACHMENT_OPTIMAL` for writes; ReadWrite (blending) keeps the attachment layout |
| Write without a read | contents undefined | `loadOp = DONT_CARE` (or `CLEAR` when the pass clears), saves bandwidth on tilers |
| last use of a transient | framebuffer back to the pool | `storeOp = DONT_CARE`, the memory free for the next aliased image |
| culled pass | not run | not recorded |
| GPU timers | `GL_TIMESTAMP` query pairs | `vkCmdWriteTimestamp2` in a query pool per frame in flight |
| bound target import | the framebuffer bound at `Execute` | the swapchain image of the frame (acquire / present semaphores outside the graph) |

## What has to change first

1. **No GL inside passes.** Passes call `RenderCommand`, `Shader`, `Framebuffer` - already an RHI layer - but several renderers
   reach for GL directly (`GPUProfiler`, `FoliageBatch` compute and indirect draws, `RenderGraph` itself for timers and the
   debug view, `OpenGLRendererAPI::CopyDepth`). Those move behind `RendererAPI`.
2. **Pipeline state objects.** GL's piecemeal state (`SetBlendMode`, `SetCullMode`, `SetDepthWrite` ...) becomes a pipeline
   description per draw; Renderer3D's `SurfaceState` is most of it already. A small cache keyed by (shader, vertex layout,
   state, attachment formats) builds the `VkPipeline`s.
3. **Uniforms.** The per-frame `ZaminFrame` block maps to a uniform buffer per frame in flight; per-draw `SetMat4` /
   `SetFloat` calls become push constants or a per-draw dynamic offset. Shaders compile from the same GLSL with
   `glslang` to SPIR-V (`#version 450`, explicit `binding` / `set`).
4. **Multiple frames in flight.** Transient heaps, uniform buffers and query pools are per frame in flight (2-3); the graph's
   per-graph data memory (`AllocateData`) is already reset per frame.
5. **Async compute (later).** The foliage culling pass is a compute pass with buffer outputs; a queue per pass type and
   buffer resources in the graph (today it only knows render targets) would come with it.

## Order of work

1. Buffer resources in the graph (foliage indirect buffers), so compute passes are declared like the others.
2. Move the remaining direct GL calls behind `RendererAPI` and add pipeline-state descriptions (still GL).
3. A Vulkan `RendererAPI` with the barrier / transient-heap layer driven by the compiled graph, the editor's ImGui on the
   Vulkan ImGui backend; the render references (`ZaminRenderTests`) must match the GL ones within the usual threshold.
4. A driver / physical GPU matrix (the P4 gate) - today's numbers come from Mesa llvmpipe only.
