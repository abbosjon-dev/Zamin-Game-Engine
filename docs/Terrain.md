# Building 3D maps and terrain

The terrain system is for authoring 3D maps: a height field, brushes, four texture layers, planting prefabs / trees / rocks, saving and static Jolt collision. It does not replace the 2D Tilemap; for 2D maps the Tilemap and the Tile palette keep working.

## Getting started

1. Open **Window → Map authoring (Terrain)**. Or create **Object → 3D → Terrain / map**.
2. Choose the size in meters and the number of points: 33, 65, 129 or 257. **Add new terrain** adds new ground to the scene; the existing map is not removed.
3. The starting height is 8 meters. Heights range over 0–128 meters: there is room for lowering too.
4. Choose the active ground in the Terrain window. **Show the selected ground** points the camera at it.
5. Turn on **Brush active**. The yellow ring in the viewport shows the radius of influence. The transform gizmo switches off so that it does not get in the way of painting; it can be picked again with `W/E/R`.

## Relief brushes

- **Raise / Lower** — changes the height inside the radius with a soft edge. The strength is time based, so the speed does not depend on the FPS.
- **Flatten** — brings the ground to the chosen target height.
- **Smoothing** — softens sharp edges with the average of the neighbouring points. One step computes from the previous field.
- **Shift** — swaps raise/lower; **Ctrl + LMB** — takes the flatten height from the surface.
- **Alt / RMB** — the usual camera controls. The brush does not work while the camera moves.

One click-and-drag is one undo step. `Ctrl+Z` and `Ctrl+Y` undo relief, paint, trees and prefabs. Painting works only in Edit mode, on a visible and unlocked terrain. To avoid damaging other ground only the active terrain is edited.

## Textures and paths

Four layers: **grass**, **soil/path**, **rock**, **sand**. Every layer has a color texture, a color multiplier, a normal map, an ORM map and tiling per local meter. The images must be in the project's `Assets` folder; paths that lead outside and symlinks are not accepted. A layer without an image uses a flat color.

In the **Ground layers** window the normal strength `0..4`, roughness `0.04..1`, metallic and occlusion `0..1` are set. The ORM channels: **R — ambient occlusion, G — roughness, B — metallic**. The scalar values are multiplied with the matching map channel. Normal maps are tangent-space, in the positive-Y format; ORM and normal maps are not converted as colors. The color texture's sRGB import flag is respected. Occlusion affects only ambient lighting and reflections.

**Paint texture** raises the weight of the chosen layer and lowers the others; the weights always add up to 1. The GPU blends colors in linear space and computes the normal and PBR layers per fragment. The UVs are continuous over the whole terrain; texture coordinates do not break between LOD chunks. On steep slopes (cliffs, mountainsides) the color and ORM layers are also read from the sides (world X and Z) and blended by the surface slope (triplanar) so that the top-down projection does not stretch; the side projections have no normal map, and the slope is lit by its own shape. Gentle slopes are read only from above, as before. Source textures use their own import size, mipmap and sampling settings. The runtime is no longer limited to a 512×512 baked albedo; the old `GetAlbedo()` is kept only for the legacy preview.

The control map is an `RGBA32F` the size of the terrain resolution: four weights, linear sampling, clamp and UVs matched to the texel centers. 66 KiB for 65×65, about 1032 KiB for the maximum 257×257. This is only the control texture's size; the source textures, GPU mipmaps and CPU copies need separate memory. An unchanged control map is not uploaded again; changing sculpt and PBR parameters does not upload it. Painting does not rebuild the geometry. The window shows the control size, the upload count and the number of maps that were not loaded.

A missing or unsafe map is replaced with the color/scalar and a flat normal. Four layers use 12 source samplers, one control map, the shared shadow and environment — 15 fragment texture units in all (the OpenGL 4.1 minimum is 16). The terrain is currently drawn with a separate draw call; GPU instancing, texture arrays, height/parallax blending and automatic shader-layer expansion have not been added yet.

## Planting trees, rocks and prefabs

In **Plant objects** mode:

- the built-in tree and rock, or your own `.zprefab` file;
- density, minimum spacing, random scale and rotation;
- a maximum slope and alignment to the surface normal;
- 128 per click, up to 5000 planted root objects per terrain.

The built-in trees/rocks are created with collision. A prefab keeps its own components. The objects become children of the terrain and are marked with the `TerrainPainted` tag. **Erase objects** affects only the objects planted on this terrain; objects placed by hand are not removed.

The button in the **Planting and fitting to the relief** section drops the planted roots onto the current terrain surface. With **Fit automatically while sculpting** on, the roots in the area a height brush touched and on its normal boundary are updated within the same Undo step. After the generator / an import use the manual fit button. For a larger or more detailed tree make a prefab from your own model.

## Generator, heightmap and water

The **Relief generator** gives a repeatable three-octave relief from a seed, amplitude and frequency. Generating updates the heights and keeps the material paint; it can be undone.

- PNG import: 8- or 16-bit grayscale; up to 16 megapixels. The image is resampled to the terrain's point count.
- `.r16` import/export: square, unsigned 16-bit, little-endian. The values map to `0..HeightLimit` meters; the resolution is not stored in the file, the square's side comes from its size.
- The first row of a PNG/R16 matches the terrain's `Z=0` edge.
- The `.zscene` stores the real float heights and the layer weights; an R16 export is accurate to about `HeightLimit / 65535` meters.
- **Map help → Add water plane** adds a transparent blue plane; change its height in the Transform. This is not water physics or a wave simulation.

When you change a texture file in an outside program, press **Ground layers → Reload textures**. Source images are cached in common through `TextureLibrary` and use the existing asset hot reload path. Reloading does not damage the geometry. When a corrupt source is refused on reimport the previous working texture is kept; the window shows a message.

## Saving and using it in the game

Save to the usual `.zscene` file with `Ctrl+S`. The texture files must stay in the project; the scene stores their asset references. The terrain data is not tied to an outside cache.

Creating a terrain also adds a Static Rigidbody 3D and a Mesh Collider 3D. During Play/Simulate the real terrain triangles become a Jolt collider: the hero and bodies can walk over the hills. The `Collision` flag turns the terrain collision off. A dynamic terrain body is not supported.

The Play copy and a Duplicate have independent height/paint and mesh caches. The editor does not change the relief in play mode. Changing the relief at runtime with a live collision rebuild, endless world streaming and road spline generation are not in this version.

For a large map use several terrain pieces. The borders are not stitched automatically; use the same border heights or the same heightmap source. Unit scale and a positive scale are recommended for authoring.

## Checking

```bash
cmake --build build-review --target ZaminTests ZaminEditor
./build-review/bin/ZaminTests 'Terrain*'
```

Heights, smoothing/flatten, paint normalization, raycast/triangle surface agreement, the seed, serializer/copy, R16 and a body falling onto Jolt are checked. Editor automation: `ZAMIN_EDITOR_TERRAIN=demo`; `ZAMIN_EDITOR_TERRAIN=test` also checks the real Undo/Redo and the scatter erase/Undo history; the optional `ZAMIN_EDITOR_TERRAIN_SAVE=/absolute/path/Map.zscene` saves a copy of the scene. Run the automation on a copy of a test project that may be changed.


## Render chunks and distance-based LOD

The terrain is split into render chunks of 32×32 cells. As a perspective camera moves away the point step goes to
1/2/4/8/16/32. Neighbouring chunks differ by at most one level; the edge of a finer chunk is joined to exactly the same
points of its neighbour, and the edge ring triangles are rebuilt to match. No hiding wall (skirt) is used to close
cracks. A 15% hysteresis reduces rebuilds when the camera hovers around a boundary. An orthographic camera is at full
detail.

The **Terrain performance (LOD)** section has the LOD on/off switch, the detail distance and the chunk / triangle /
rebuilt-chunk counters of the last drawn view. A larger distance factor keeps more detail. The counters show the
geometry handed to the renderer; they are not to be read as the real GPU frame time or the number of chunks visible on
the screen. An extra scene view can be the last view counted.

Sculpting rebuilds the chunks affected by the changed height points and their normal derivatives. Painting only updates
the GPU control map. One active GPU mesh is cached per chunk; LOD variants do not pile up without limit. Collision,
the heightmap and the brush raycast work from the full height field. LOD does not simplify the physics.

For now this is distance-based LOD; screen-space error and geomorphing come in later stages. Disk streaming of tiles
with stitched borders is the [Tiled terrain](#tiled-terrain-streaming-a-large-map) component. GPU splat/PBR layers exist.

CPU regressions: `TerrainLODTests.cpp`. For a real GL cache/rebuild test `ZAMIN_EDITOR_TERRAIN=lod-test` creates a
257×257-point, 256×256-meter map and runs the far/near/orthographic/sculpt/paint cache checks. The optional
`ZAMIN_EDITOR_TERRAIN_SAVE` saves the test scene. Pick a separate empty test project to run it.


P1 check (2026-11-10): 656 unit tests, 12 render cases and the editor's 265 steps passed without errors.
A 257×257 field is made of 64 render chunks: the full geometry is 131072 triangles, the LOD at 4096 meters 128.
A screenshot of a normal editor view shows 23056 triangles. These are geometry counters; the FPS depends on the
backend and hardware separately. The real GL check confirmed 0 GPU mesh rebuilds for an unchanged mesh, 1/64 for a small
sculpt and 0 for paint. The orthographic view kept 131072 triangles. Corners/manifold edges and final chunks one cell
wide were tested too.


GPU material regression (needs a GL context):

```bash
cmake --build build-review --target ZaminTerrainSurfaceTests -j3
LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=2 xvfb-run -a ./build-review/bin/ZaminTerrainSurfaceTests
```

The test compares the color/ORM/normal/AO results with precomputed pixel values; it also checks picking, wireframe, binding with a native mesh, UV tiling, source reload/recovery, UV agreement across LOD chunks, shadow atlas resize, the control cache/resize and safe paths. The CPU tests cover the new fields, copying, the defaults of old scenes and corrupt PBR values. Native C++ game modules must be rebuilt when the engine SDK structures change; the SDK ABI preflight refuses mismatching modules before they run; [SDK compatibility](Scripting.md#native-sdk--abi-compatibility).

`ZAMIN_EDITOR_TERRAIN=material-test` selects the existing terrain in a MapWorkshop copy, checks that the 12 PBR maps are loaded and opens the terrain window. It does not create new relief. Float weights are not re-divided during validation for a small rounding error: otherwise some weights could flip between two values and call a control upload every frame. After GPU sampling the weights are normalized again; this case is tested in the CPU and GL regressions.


P2 check (2026-11-10): the Release build and the UI-free standalone were built; 696/696 unit tests, the 12/12 render regression, the GL 4.1 terrain pixel/cache suite, the editor `material-test` and the MapWorkshop export tests passed. The export contains all 12 PBR maps; the Player passed the screenshot and started after the folder was moved. The editor opened with a 67600-byte control map, 1 upload and 0 missing maps. The logs and images are in `build-review/TerrainPBR/`. These are Mesa llvmpipe correctness tests, not a physical GPU frame-time estimate.


## Reprojecting foliage onto the surface

`TerrainFoliage::Reproject` changes, in Edit mode, only the `TerrainPainted` roots that are direct children of the terrain. X/Z, scale and the prefab children are kept; aligning to the surface normal is optional. The height offset is in the terrain's local coordinates. Locked/hidden objects, objects outside the map and other hand-placed objects are skipped. At most 5000 roots are changed per call. The region and offset parameters are in the API too; reprojecting during gameplay/Simulate is refused.

Fitting with the button and automatically with the brush goes into the Undo/Redo history. The automatic fit checkbox, normal alignment and the offset are editor session settings in this version; the changed transforms are saved through the scene/prefab. The scene instancing counter shows the mesh instancing of the whole scene. This entity authoring path is separate from packed foliage; HLOD and streaming are later work.

`ZAMIN_EDITOR_TERRAIN=foliage-test` changes the height in a MapWorkshop copy, fits the roots and checks the real editor Undo/Redo state. Do not run it on the original project; it is meant for a test copy.

## Packed foliage and two-model LOD

`Rendering → Packed foliage` stores up to 65536 static instances inside one entity. The inspector sets the near/far primitive or model, the tint, the LOD and view distances, hysteresis, the backend and shadows. There are buttons for creating a grid and for placing onto the surface of the direct parent terrain. The instance transforms are saved through scene/prefab/copy/undo; model paths are written with the asset UUID. The terrain brush's old entity-reproject checkbox does not update packed instances automatically: fit them with their own button.

With OpenGL 4.3 a compute shader checks the frustum/distance per instance, picks its LOD, writes the visible instances compacted into one buffer per set (near LOD from the front, far LOD from the back) and prepares the indirect draw commands (`glDrawElementsIndirect`, one per model part and LOD; the far commands' base instance points at the back) on the GPU. OpenGL 4.1 or the CPU backend applies exactly the same rules on the CPU and uses instanced draws of streamed buffers. The LOD is chosen by the distance to the center; distance culling also takes the bounds radius into account. Hysteresis reduces flicker at the boundary. When the camera changes the static source transforms are not uploaded again; the CPU backend updates the visible instance buffers. The inspector's **Culling** combo selects Auto (GPU when available), CPU or GPU; both paths give the same per-LOD counts (checked in the GL oracle and the benchmark).

**Shadows.** The same pass also builds a shadow set: the instances inside any of the shadow cascades' light-space volumes (per LOD, minus the HLOD-replaced ones). The cascades draw that set (far LOD instances with the far mesh) instead of every instance; the batch as a whole is still culled per cascade first. The shadow set is drawn into each cascade (not culled per cascade or by what the camera sees).

**HLOD.** With **HLOD distance** above 0 (between the LOD and the view distance) the instances are grouped into a world X/Z grid of **HLOD cell** squares (doubled automatically until at most 4096 cells remain). Each cell is baked into one merged low proxy: up to 4 x 4 clump pyramids over the bounds of the instances in each sub-square, in world space, coloured like the far LOD (no maps). A cell farther than the HLOD distance fades from its instances to its proxy over **HLOD transition** metres with a 16-step screen-door dither (an instance at step t drops the Bayer cells below t, the proxy keeps exactly those, so each pixel is drawn once); past the transition the cell's instances are dropped from both sets and only the proxy draws (one `glMultiDrawElements` per transition step, usually 1-3 draw calls per batch). Proxies cast no shadow. The bake is deterministic (FNV-1a hash of every cell's source; the same instances always give the same bytes) and cached per cell: an edit (regenerating, projecting to the terrain, a future brush) rebakes only the cells whose content hash changed and copies the others. The cell step is computed on the CPU from the same table for both backends.

**Stats and debugging.** The inspector shows the backend, the instances per LOD and in the shadow set, the HLOD cells (drawn / in transition / replaced instances, the last bake's rebaked and reused cells and its hash) and the culling time: the CPU path's whole pass, or what issuing the GPU pass costs plus its GPU time from timestamp queries (a few frames late, never waited for). The **Stats** panel sums the same over every batch (`Foliage LOD / HLOD / culling` rows) and `RenderStatistics::Format` (ZAMIN_EDITOR_STATS / ZAMIN_PLAYER_STATS) prints a foliage part; the profiler has a `Foliage culling` scope. **LOD/HLOD colours** colours every packed batch: near green, far yellow, HLOD magenta (the transition shows as the dither between them).

The GPU visibility counters show the last ready result of three asynchronous fence slots. The renderer does not wait for them; `DebugVisibleCounts` / `DebugShadowCounts` are blocking oracles only for tests/tools. The CPU memory estimate in the inspector covers the batch arrays and the HLOD bake and the GPU estimate the instance/SSBO/command buffers and the proxy mesh; the component copy, model textures, the driver and the overall process RSS are separate.

The batch accepts static opaque/cutout meshes and up to 128 model parts per LOD; with a skinned, morph or transparent part the whole model is refused. The winding must be the same within one batch. No collider/script entity is created per instance; the picking ID and the visible selection outline belong to the whole component (proxies pick it too). An occluded packed silhouette is not drawn. Billboard impostors (textured cards), disk streaming of baked HLOD and a per-instance brush are later work; the HLOD bake lives in memory with the component's runtime cache.

The repeatable GL oracle:

```bash
cmake --build build-review --target ZaminFoliageRenderTests -j3
LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=2 xvfb-run -a ./build-review/bin/ZaminFoliageRenderTests --require-gpu
LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=2 MESA_GL_VERSION_OVERRIDE=4.1 MESA_GLSL_VERSION_OVERRIDE=410 xvfb-run -a ./build-review/bin/ZaminFoliageRenderTests
```

The oracle checks 4096 instances, five camera states and CPU/GPU pixel/count agreement, hysteresis, the source upload cache, picking, wire/shaded-wire, shadows and switching the backend; then, with HLOD and a shadow-casting sun, five more cameras where the CPU and GPU paths must agree on the camera counts per LOD, the shadow set per LOD, the replaced instances and the drawn/fading cells (and the pictures), the GPU timestamp result, the LOD/HLOD debug colours, a one-cell rebake after an edit and switching HLOD off. `ctest -R FoliageGPUCulling` runs it under xvfb (label `gui`). This is a Mesa correctness test; it is not evidence of physical GPU speed. The dense scene benchmark is `Tests/foliage_bench.sh` ([Benchmarks](Benchmarks.md#dense-packed-foliage-zaminbench---foliage)).

V1 check: 711/711 unit tests, 12/12 reference renders, the GL 4.3/4.1 foliage oracle, SDK compatibility and the runtime without UI passed. `FoliageWorkshop` was reopened, exported and started from another folder. In the control view with 4096 instances 54756 triangles were drawn instead of 491520; camera input did not increase the uploads. This is a geometry and correctness measurement; physical GPU frame-time acceptance is still separate. The evidence is in `build-review/PackedFoliage/`.


## Tiled terrain: streaming a large map

A **Tiled terrain** component (`TiledTerrainComponent`, *+ Component → Rendering → Tiled terrain (streamed)*) draws a
map that does not fit one terrain: a `.zterrain` file (the grid, the four material layers, the foliage look, the
per-tile foliage counts) and its tile folder `<name>.tiles/<x>_<z>.ztile`. Every tile file holds its heights, control
weights (RGBA8) and foliage instances, and the tile at every LOD level: level *k* keeps every 2^k-th sample, so two
neighbours keep exactly the same samples on their shared edge at every level. A read takes only the bytes of the level
it needs (and the foliage only when the tile is near enough to show it).

**Streaming** (`TerrainStreaming::Update`, once a frame from the scene's 3D pass, around the camera that draws it):

1. Tiles whose rectangle is within `LoadRadius` are wanted; a resident tile stays until it is beyond `UnloadRadius`.
2. Each wanted tile's LOD comes from its distance: full detail nearer than `LODDistance`, one level coarser for every
   doubling of the distance, at most `MaxLOD` (a 10% dead band keeps a tile at its level while the camera hovers at a
   threshold).
3. **The memory budget** (`MemoryBudgetMB`: the resident tiles' CPU heights/weights plus their estimated GPU control
   texture and mesh, plus foliage): the plan takes the tiles nearest first; over the budget the farthest are made
   coarser first and dropped last. The budget is a hard limit - when the resident and in-flight bytes are over it (the
   budget was lowered, the camera jumped) tiles are evicted, farthest first.
4. **Async IO**: reads run on one background reader thread, at most `MaxLoadsPerFrame` started and made resident a
   frame; a tile keeps drawing its old level until the new one is in, a cancelled read is dropped when it finishes.
   With `AsyncLoader` off (headless captures, `ZAMIN_MAX_FRAMES`) the reads are synchronous and frame-exact.
5. **No seams between tiles of different LOD**: every resident tile is an ordinary terrain (GPU layers, its own patch
   LOD with full-detail borders, picking) and gets the LOD difference of each neighbour (`TerrainComponent::EdgeLOD`,
   runtime only). The finer tile's outer chain then follows only the coarse neighbour's samples and the ring is
   re-triangulated - the same stitching the patches of one terrain use - so the two meshes meet on exactly the same
   polyline: no cracks and no skirts. Shading normals stay local to each tile.
6. While the game runs, full-detail tiles within `CollisionRadius` get static Jolt mesh colliders (made and removed as
   the tiles stream); before the first physics step the tiles around the primary camera are read at once, so a
   character does not fall through the first frames.

**Editing**: select the entity and open **Window → Map authoring**. The brush (raise, lower, flatten, smooth, paint)
works across tile borders: every tile the stamp reaches is read at full detail at once, edited with its tile-local
centre, then the copies of every shared edge and corner sample are made equal again; the foliage on the edited ground
follows the new height. Edited tiles stay resident at full detail until **Ctrl+S** (or **Save tiles** in the inspector)
writes them with all their levels and the `.zterrain`. **Undo stroke / Redo** in the inspector restore the tiles of a
stroke (the tiles are not part of the scene's own Undo history). **Convert to tiles** splits the active single terrain
(and the packed foliage standing on it) into a tile set - the **migration from the single-terrain format**: when the
cell count is a multiple of the tile's, the samples are copied exactly, otherwise they are resampled onto the nearest
whole number of tiles. **New tiled terrain** makes a generated tile set (`TerrainTileTools::Create`).

**Statistics**: the inspector shows resident / all tiles, those loading, the memory against the budget and the LOD
counts; the Statistics panel has tiled terrain lines (resident, loading, LOD counts, memory and its peak, loads and
unloads this frame, the most in one frame, bytes read, the update time, colliders, over-budget drops); the profiler has
a "Tiled terrain streaming" scope. **Tile LOD colours** paints the tiles by LOD (0 green, 1 yellow, 2 orange, 3 red).

![The tiled terrain of StreamingWorkshop with its tile LOD colours](images/tiled-terrain-lod.jpg)

*Projects/StreamingWorkshop: 8 x 8 tiles of 33 samples streamed around the editor camera, coloured by LOD.*

Tests: `TerrainStreamingTests.cpp` (tile files and levels, damaged files, shared samples, the budget with coarsening,
drops and evictions, loads per frame, the unload radius, background reads and cancellation, watertight borders between
LODs and the failure without the stitch, sculpting across a corner of four tiles with Undo/Redo and save/reload,
migration exact and resampled, the scene file); `Tests/atlas_terrain_editor_test.py` (the editor: stats, LOD colours, a
stroke across tile borders saved with Ctrl+S, shared edges equal on disk); `ZaminBench --terrain-tiles`
([Benchmarks.md](Benchmarks.md#terrain-tile-streaming-zaminbench---terrain-tiles)). V1 limits: a tile set is a flat grid
with one height range (no floating origin beyond the world streaming's limits); normals are not shared across tile
borders (a faint shading seam can show at a steep border); per-stroke Undo is separate from the scene history; collider
rebuilds after a sculpt happen when the game starts, not in Edit mode; GPU-side memory is an estimate, not a VRAM
measurement; the foliage's own packed LOD/HLOD applies per tile.

## World-cell manifest — the metadata base for streaming

`WorldManifest` in `Zamin/Scene/WorldManifest.h` describes 2D and 3D maps in one format. XY cells are used for 2D, XZ or XYZ for 3D. A `.zworld` JSON file has the `Format` value `ZaminWorld` and the `Version` value `1`; `Name`, `Origin`, `CellSize` and `Cells` are required. Every cell has a non-zero 16-hex-digit `ID`, three integer `Coordinate` values, a `Layer`, a `.zscene` `Scene` path relative to the asset root, `CPUBytes`, `GPUBytes` and a `Dependencies` list of UUIDs.

Within one layer coordinates do not repeat; other layers can sit on top of each other in one place. `DependencyOrder` returns the dependencies first and the ready cells in the manifest's index order. Missing, duplicate, self-referencing and cyclic dependencies are refused. `Bounds` gives a double-precision metadata AABB; the renderer has no floating-origin system yet. `DeclaredMemory` only adds up the CPU/GPU estimates the author gave; it is not a measurement of real residency or VRAM.

`Deserialize` and `Load` keep the previous manifest on an error; `Serialize` does not replace the output text on an error either. `Save` checks first, then replaces the file atomically. Parsing can run on a separate worker thread into an independent object; writing to the same object in parallel needs outside synchronization. Limits: an 8 MiB file, 32 levels of JSON nesting, 4096 cells, 64 dependencies per cell, ±1 000 000 on the coordinate axes, 1 TiB per CPU/GPU estimate. A repeated JSON key is refused as well.

`ResolveScene(assets, cell)` checks for traversal, absolute paths and escaping the root through a symlink on disk. For a missing scene a safe path can be returned: the later loader must report the IO error separately. This check does not block the disk from changing between it and a later file open. Loading a manifest creates no entities, colliders, scripts or GPU resources. The runtime streaming, its budgets and the editor's World panel are below ([world partition v2](#world-partition-v2)).


## WorldCellLoader — CPU staging on a worker

`WorldCellLoader::Create(manifest, assets, limits, error)` in `Zamin/Scene/WorldCellLoader.h` checks the manifest, pins the Linux asset directory with an FD and opens 1–4 private workers. Even with the `JobSystem` off, disk reads and parsing do not run on the owner thread. `Create` and every API call belong to a single owner thread; a call from another thread throws `logic_error`. A construction error returns `nullptr` and an explanation.

`SetWanted(cellIDs, error)` replaces the list of cells chosen by the camera/layer, together with their full dependency closure. An unknown UUID or a closure that does not fit leaves the previous choice unchanged. A new request goes `Queued → Reading → Ready`; an error leads to the `Failed` state and the dependants get a clear error too. Parsing starts after a dependency is `Ready` or `Transferred`; this does not mean the scenes are activated.

Every new request has a monotonic generation number. Removing a cell from the choice drops the staged data or marks the worker for cancellation; adding it again creates a new generation. When an old worker finishes, its result does not mix into the new request. The same choice keeps the generations; to retry a failed cell, remove it and add it again. Unloading active game entities is not yet part of this API's job.

Call `Poll(maxCompletions)` every frame: it announces at most that many ready results, does not wait for unfinished workers and queues the dependency-ready work that fits. `GetStatus(id)` gives the state/generation/error/file bytes, `GetStats()` the queue and reservation counts. `TakeReady(id, generation)` hands over only a matching ready result as a `unique_ptr<SceneLoadJob>`; at that moment the state becomes `Transferred` and the loader's reservation is freed. This state is not activation. The caller is now responsible for the received job and its memory; include `SceneSerializer.h` to use/destroy it. The next `Poll` accepts work into the freed capacity.

Defaults: 2 workers, 128 wanted cells (with dependencies), 16 MiB per file, a 64 MiB source reservation, 262144 JSON key/value nodes and 32768 entities. Every queued/running/ready job reserves the maximum file size up front; a cancelled unfinished job also stays fully counted. **The source reservation is not a real RAM/VRAM limit**: the DOM, parser scratch, migration and jobs handed to the caller are outside it. The hard configuration limits: 64 MiB per file, a 512 MiB source reservation, at most 64 reservation slots, 1 000 000 nodes and 100 000 entities. When there is no free capacity the queue waits.

The worker refuses symlinks in every child segment with `openat`/`O_NOFOLLOW` (even a symlink pointing inside the root is not accepted). `O_NONBLOCK` and `fstat` keep FIFOs/devices/directories from being read as a scene; when the file length changes while it is being written, the result is refused. Even when the asset root is swapped for another directory, an existing loader keeps looking at the directory it opened. Only `.zscene` JSON text: `Scene`, `Version`, `Entities` are required, with 64 levels of nesting and a duplicate-key check. Migration from 0 to the current scene version runs on the worker, a future version is refused. The binary cache and the `.znav` sidecar are not connected yet.

Reading is in 64 KiB chunks, and the SAX check sees cancellation at node boundaries; it does not stop the following DOM parse/migration stage midway, but drops its result when it finishes. The destructor cancels and joins the workers; a filesystem operation stuck inside the kernel is not guaranteed to be interrupted at once. `Poll` is limited by count; there is no hard millisecond deadline for freeing the DOM or for a later `SceneLoadJob::Build`. Build must run only on the main thread, in the matching active project's asset context. Texture decode/upload, the physics/script lifecycle, automatic camera selection, activation/unload and residency integration are the next stage.


## The large runtime package: camera-driven 2D/3D streaming

`Project.StreamingWorld` is the path of a `.zworld` inside `Assets`. When Play/the Player starts, the `SceneManager`
reads the manifest and its `Streaming` policy. The **Window → World Streaming** panel saves the manifest/policy and
links it to the project. During the game the panel shows the active/loading/build/failed cells, the viewer on the grid,
the input reservation and the declared budgets; there are retry, reconnect and disable. The manifest is saved with its
policy through `WorldStreaming::SaveDefinition`; the plain `WorldManifest::Save` saves only the metadata. Cells can be
added and their scene/layer/coordinate/CPU/GPU estimates edited.

Selection works by AABB distance: a new cell inside `LoadRadius`, while a previously selected cell is kept until it
leaves `UnloadRadius`. `AxisMask` XY=3, XZ=5, XYZ=7; the dependency closure is taken from the active `Layers` list. The
nearest cells come first; precomputed dependency bitmasks save a graph traversal every frame. A closure that does not
fit is not partly activated.

The policy limits `MaxResidentCells`, `MaxResidentEntities`, `MaxEntitiesPerCell` and the declared CPU/GPU
reservation. While old active cells still stand within the unload limit, new cells are admitted only into the
remaining capacity. These declared figures are not the real process RSS/VRAM; a residency/eviction policy for the shared
asset caches and physical GPU acceptance are still separate work. The source IO reservation is counted separately too.
A zero estimate means the author gave no resource estimate.

On the main thread the scene build runs in pieces, with asset resolve limited by entity count and the
`MainThreadMilliseconds` soft budget. Even with a small budget at least one build/resolve quantum runs, which prevents
starvation. `MaxBuildingCells`, `MaxResolveEntitiesPerFrame`, `MaxActivationsPerFrame` and `MaxUnloadsPerFrame` limit
the work in one frame. A single entity/asset operation, hierarchy linking, physics/script activation or an unload
callback is not interrupted midway; this is not a hard frame deadline. With `AssetStreaming` off (the default, old
worlds) the texture/model IO in resolve can be synchronous; with it on they load with the
[asset budget](#the-asset-budget-residency-limits-and-the-camera-path) below.

All the entities of a cell are moved into the anchor scene together through `Scene::ImportStagedCell`. Physics, scripts
and effects start once every copy and the hierarchy exist; that is why the anchor's player and a streamed floor share
the same 2D/3D collision world. UUIDs and internal references are kept, and a collision is refused before any mutation.
On a copy/start error the imported objects are rolled back; rolling back the outside side effects of a user C++
callback is not guaranteed. The authored transform inside a cell is local; `Origin + Coordinate * CellSize` is added to
the root.

Activation/unload runs at the end of `SceneManager::ProcessRequests`; do not call the streaming host APIs inside a
callback. Dependency cells become Active first, and unload goes in reverse dependency order. Unload destroys the owned
UUIDs from the anchor; bodies and the script lifecycle go through the normal entity destroy path. The bus payload of
`WorldCellLoaded` / `WorldCellUnloaded` is `WorldStreaming::CellEvent`. The anchor is protected from being unloaded on
its own. Stop removes the world's objects; Start again leaves no duplicates. A Single scene load clears the world; it can
be connected again through the host for another level.

`Projects/WorldWorkshop3D` — 36 cells; `Projects/WorldWorkshop2D` — 24 cells. Press Play and move the camera with WASD.
`ZAMIN_WORLD_AUTOTOUR=1` takes the camera to a new area, an empty area and the starting point every 120 frames; the
window title and the log show the active/load/unload statistics. The geometry, colors and the physics probe are built
from authored primitives, without outside assets.

V1 limits: the scene files are separate per cell, and entity UUIDs are unique across all loaded content; a SubScene
component inside a cell is refused. A runtime offset larger than ±1 000 000 units is refused until there is a floating
origin. Layer/policy changes are applied with Save + a runtime reload. When a scene file is renamed, update the manifest
path in the panel. There is no binary world sidecar, HLOD, polygon navmesh or physical VRAM measurement; the RSS /
requested GPU limits are below, and saving the cells' state to disk is in the checkpoint section.

Export adds the configured manifest and its scene/asset closure to the build list; the unused asset filter keeps that
closure. A missing/unsafe manifest or scene is an error in the export preflight.


### World terrain and borders

`TerrainTools::GenerateWorldTile` (`Scene/TerrainTiles.h`) samples absolute X/Z coordinates with the same
seed/base/amplitude/frequency. In neighbouring cells the shared points have the same height; the world Y offset is
subtracted from the local height. When the result falls outside the height limit nothing changes.
`StitchTiles` works only for two terrains that are only translated and share a complete border. The resolution
intervals must be in a whole-number ratio; the finer border is fitted to the shared coarse polyline. The blend rows
reduce the correction gradually into the inner rows. This is C0 geometric continuity; shading normals are not shared
between cells automatically. Changing another border of a cell later can affect an earlier corner; for a large tile set
use the same world generator.

`LockBorderLOD` is saved/copied and keeps the outer patches at full precision; the inner LOD adapts to the distance.
That is why a small, single-patch cell stays at full detail. The Terrain panel has the world parameters, the generator
and the neighbour stitch actions; the edit scene undoes them through its Undo history.

### Residency and observed memory pressure

Through `CacheEntriesPerKind` and `MaxCacheEvictionsPerFrame` the world policy clears idle cache entries in the order
model → material → mesh → texture. Automatic and manual trims share one eviction allowance within a world tick; the LRU
metadata of entries removed by thumbnails/reimports is cleared too. Within every library the oldest cache acquisition
goes first; the mesh library keeps its OBJ and primitive groups separately and checks OBJ first. Live `shared_ptr`
owners, background model/texture loads and queued mesh uploads are pinned. GPU destructors run on the main thread; GPU
resources are not destroyed under the texture cache mutex. The thumbnail `GetLoadSerial/ReleaseUnused` semantics are
kept separate from the LRU count. This policy does not apply to the prefab/audio/font/shader caches.

`ObservedRSSLimitBytes` is the Linux `/proc` RSS signal; `RequestedGPULimitBytes` is the sum of the tracked texture,
render target and mesh allocations. A zero threshold turns the signal off. They are not a physical VRAM measurement or a
hard allocation cap. At the limit idle caches are trimmed and new admission/build/resolve stops; objects already alive
are kept, and unneeded cells are unloaded first. Work resumes when the value drops below the `PressureResumeRatio` low
watermark (the threshold is rounded to the nearest whole byte, at least 1). RSS is read at most every half second;
malloc may not return freed pages to the OS at once. When pressure stays high because of pinned or staged objects, the
camera/policy/content must change. A cache scan and a single resource destructor are not preempted; the number of
evictions is limited, and there is no hard frame deadline guarantee. The editor shows the RSS/GPU histories,
pinned/loading/evicted, pressure frames and a manual trim.

### The asset budget, residency limits and the camera path

**The asset budget** (`Streaming.AssetStreaming: true`, default `false` — old `.zworld` files work unchanged). Once a
cell is built it moves to the new `Staging` stage:

1. The main thread lists the cell's `SpriteRenderer` / `Tilemap` / `UIImage` textures, the `MeshRenderer` model, its
   inline maps and the `.zmat` materials (it loads nothing).
2. `WorldAssetStager` (`Scene/WorldAssetStager.h`, 2 private workers) decodes / parses the files: the
   texture pixels and the **mip chain** (2×2 averages) are prepared on the worker, a model is parsed without a GPU with
   `Model::Stage`, and a `.zmat` is read only for its texture names. Strict budgets: `MaxAssetFilesPerCell`,
   `MaxAssetFileBytes` (the file on disk), `MaxAssetBytesPerCell` (decoded pixels + meshes; refused from the image header,
   **before** decoding) and `MaxStagedAssetBytes` (the total; while a ticket is being prepared the full cell budget is
   reserved, then its real size; a ticket that does not fit waits). The workers run at the main thread's priority,
   not a lower one: they share locks with it (the stager's, the texture/model caches', the upload queue's), and a
   lower-priority worker preempted while holding one leaves the main thread waiting until the busier threads have had
   their turn (priority inversion: 30–124 ms in one frame on a saturated 4-vCPU machine at nice 10, at most 8 ms at the
   same priority, the same frame times on an idle machine).
3. The main thread takes the ready files with `TextureLibrary::LoadStaged` / `Model::Load` (neither decoding nor GL
   calls) and they are uploaded to the GPU in `AsyncLoader::Update` with a **frame budget**: at most
   `MaxAssetUploadsPerFrame` calls and `MaxAssetUploadBytesPerFrame` bytes. A texture is sent row by row
   (`glTexSubImage2D`; the storage first — a separate chunk, then the base level and the mip levels); until it is fully
   uploaded it is bound as a placeholder and `GetRendererID()` returns 0. A mesh is not split: a cell with a mesh larger
   than the frame budget is refused.
4. Only when every asset is on the GPU is the cell resolved and activated — a half-loaded cell is not drawn.

A cell over budget becomes `Failed` with the file name and both numbers (it shows in the panel; **Retry** once fixed). A
missing or corrupt file is reported once, not decoded again, and the cell loads without it. When a cell is left before
it activates its ticket is cancelled: the prepared pixels are dropped, a half-uploaded texture leaves the cache and the
GPU allocation is returned (`Stats::AssetCancellations`). Cache releases also stay within `MaxAssetReleaseBytesPerFrame`
requested GPU bytes per frame (a single entry can always go). `Stats::MainThreadImageDecodes` / `MainThreadModelParses`
— the number of decodes/parses on the main thread since the world started; it stays 0 when no file is loaded outside the
staging path. While a world runs the upload budget belongs to the whole process (`AsyncLoader::SetUploadBudget`); when
the world closes the previous value comes back. The host calls `AsyncLoader::Update` once per frame (the `Application`
does so).

**Not** in the budget: terrain layer textures, fonts, animation clips, the decode size of images embedded in a model
file (their upload is in the budget), the small JSON read of a `.zmat` and textures found again by UUID (moved) — they
load as before and show in the counters. Creating/destroying GL objects takes the driver's time: the byte budget bounds
the work, not the milliseconds.

**Residency limits.** `ObservedRSSLimitBytes` and `RequestedGPULimitBytes` stop new work as before. With
`EvictOnPressure: true` they become limits:

- when cache trimming cannot give anything else, the **farthest** cell that no admitted cell depends on is evicted (the
  normal unload path: capture, event); the cell the viewer stands in is never evicted; an evicted cell is held for
  `PressureCooldownFrames` frames (`CellInfo::Held`, an orange border on the grid);
- the GPU signal is exact and immediate — one cell per frame. RSS is observed (once every half second): first the freed
  heap memory is returned to the OS on a helper thread (`MemoryStats::ReleaseFreeMemory`, glibc `malloc_trim`), then
  when a new sample is still above the limit one cell is evicted every 0.75 s;
- with `AssetStreaming` the requested GPU bytes of a prepared cell are known: when it would push past the limit it is
  **not loaded at all**, its measured size is remembered (`CellInfo::MeasuredGPUBytes`) and it waits until that much room
  is free; while a cell is waiting, idle cache entries are given up first.

These are requested GPU bytes and observed RSS — not physical VRAM. The RSS limit acts after the fact: when the limit is
crossed, a cell being prepared and its uploads may still arrive (at most `MaxAssetBytesPerCell`). Memory created during
resolve (terrain meshes) is not counted in advance.

**The camera path and the report.** `WorldTour` (`Scene/WorldTour.h`, `.ztour` JSON): camera keys tied to frame numbers
(`Frame`, `Position`, `Jump` — jump on that frame), `Warmup` frames. The position is computed only from the frame number,
so two runs ask for the same cells on the same frame. Player: `ZAMIN_WORLD_TOUR=<file.ztour>` (relative to the asset
root or absolute) moves the main camera (a root entity) along that path, and `ZAMIN_WORLD_REPORT=<file.json>` writes for
every frame the frame time, the `WorldStreaming` update and `AsyncLoader` work (ms) — in wall time (`WorldMs`,
`UploadMs`) and in the main thread's CPU time (`WorldCpuMs`, `UploadCpuMs`, `Core/ThreadClock.h`: without the time the
thread was preempted or its virtual CPU stolen by the host) with the context switches inside that work (`StreamWaits`:
voluntary — it blocked on a lock, a driver wait or IO; `StreamPreemptions`: involuntary) — the bytes/calls sent, RSS,
the requested GPU bytes, the reserved staging bytes, the active/admitted/build/failed cells and the camera position, and
at the end p50/p95/p99/max, the policy and the world counters (`"Complete": false` when the tour did not finish).
`AsyncLoader::Stats` and `WorldStreaming::Stats` carry the same CPU times and switch counts.

Sample: [`Projects/WorldGallery3D`](../Projects/WorldGallery3D/README.md) — 24 cells, 32 PNGs, 8 OBJs;
`Tools/make_world_gallery.py` creates it and its heavy copy (2048 px, 5184 triangles) deterministically.
The measurements — [Quality.md](Quality.md#the-world-asset-streaming-package--2026-11-23).

### Grid navigation across cells

`NavigationMode` 0 (off), 2 (XY), 3 (XZ plus heights); `NavigationMaxCells` limits the union grid's memory
(default 262144, policy maximum 1048576). Only the active, baked NavGrids in active streamed cells are merged with
`BuildNavMosaic`. The cell size, grid alignment and climb rule must be the same; an overlap/mixed resolution/budget error
shows in the panel, the old mosaic is removed and no stale path is kept. An unloaded area is blocked; cost, floor height
and the source's carved walkability are copied. When the source revision, carve revision, serial or the set of cells
changes the mosaic is rebuilt; automatic agents replan. An explicitly authored grid reference wins.
`GetNavigationEntity(dimension)` belongs only to the world anchor. World close/Stop destroys the mosaic entity too. This
is a bounded, synchronous grid rebuild; an incremental polygon navmesh, multi-storey floors and a cross-resolution portal
system are separate later work.

## World authoring and the checkpoint workflow

**Window → World Streaming → Create a new 2D / 3D world** creates a new bundle: an anchor camera, a 3D sun, the cell
scenes, metadata and a manifest. 1–256 cells, a cell size of 8–256, terrain resolution 9/17/33/65. The navigation cell
size must divide the world cell's sides evenly. The terrain is created in global coordinates with the same seed. The 2D
sample gives ground, a static obstacle and XY navigation.

`WorldGridSettings::TemplateScene` is an optional cell-local `.zscene` inside Assets. The template goes through the
worker loader's byte/node/symlink protection; cameras and SubScenes are refused. The hierarchy and components are copied,
and the UUIDs and internal entity references are remapped for every cell. When a template is used its terrain/nav
content is kept; the generator does not recreate it automatically.

`CreateWorldGrid` is a CPU authoring action: every file is prepared in a new, private staging folder, then published
together through the pinned Assets FD with Linux `renameat2(RENAME_NOREPLACE)`. An existing bundle, a traversal name, a
root symlink and wrong parameters are refused. On an error the staging is removed and the result/config are kept. In the
editor **Link to project and open anchor** saves the config and opens the anchor. Opening a single cell scene and pressing
Play does not start the whole configured world; the automatic world is connected only for the start/anchor scene.
Template and grid creation are explicit, synchronous authoring operations; 256 large cells can keep the UI busy for a
while.

### Checkpoint state

`WorldCheckpoint` stores a complete serialized scene copy of every cell. A missing entry means the authored source;
empty `Entities` means removed cell content. The world manifest identity is compared in full as canonical JSON,
independent of formatting. Another world, duplicate keys/IDs, a wrong hierarchy, SubScenes, symlinks/FIFOs, and corrupt
or oversized files are refused. Limits: 8 MiB per cell, 64 MiB of source in total, a 160 MiB envelope, 32768 entities per
cell and a JSON depth of 64; the runtime policy may allow even fewer entities. These are serialized byte limits, not a
hard cap on the process RSS. The SAX node limit of a single scene JSON applies too.

The `WorldStreaming` host APIs (outside callbacks, between frames):

- `SetCaptureOnUnload(true)`: takes a RAM snapshot of a leaving cell. It does no automatic disk IO.
- `CaptureCell(id, error)`: a single active cell; `SaveCheckpoint(file, error)`: an explicit synchronous atomic write of
  the active cells + the previously captured state. On a save error the previous disk file stays.
- `RequestRestoreCheckpoint(file, error)`: preflights the file and every component in a staging scene; once valid, it
  unloads the old cells frame by frame and admits the snapshots again. The new IO/parse runs on the worker; old
  generations are cancelled/discarded. An invalid preflight does not change the live world.
- `RequestResetToAuthored(error)`: frees the RAM snapshots through the same staged retire/load; the disk checkpoint is
  not deleted.
- `GetCellEntities`, `AdoptEntity`, `RemoveCellEntity`: taking a spawned subtree into explicit ownership and removing it.
  Stealing an entity from another cell, going over the quota or mixed ownership are refused.

In the checkpoint the root transform goes back to cell-local coordinates; child-local transforms and UUIDs are kept. A
removed entity does not reappear, and an adopted actor comes back from disk too. On capture an outside parent and a child
without ownership are refused: adopt/detach the subtree first. An automatic capture error stops the unload instead of
silently destroying the cell, and the panel shows the reason. Ownership is not spatial migration: keep a moving
persistent player in the anchor or manage its ownership yourself.

A snapshot restores the transform/terrain and the components / stored script fields the serializer saves. Arbitrary C++
instance heap, physics velocity/contact replay, timers and outside service state are not saved automatically. Derived
nav/physics/GPU state is rebuilt on activation. A snapshot restore does not bring back an old asset version; the assets
come from the current project. The authored world files do not change.

### Script-safe commands and background writes

From a script callback use `WorldStreaming::Enqueue(Command, error)` instead of the host mutation APIs.
`CommandKind`: Capture, Save, Restore, Reset, Adopt, Remove. The queue stores engine-owned data; it keeps no plugin
closure that would run after a hot reload. A serial is returned (0 — refused), 64 pending in all, at most 4 started per
tick. The next command waits until the Save IO finishes. The result of a Restore/Reset command means the validated
request was accepted; the reactivation continues through the normal cell stages. Check that the actor is ready too.
The `WorldCommandCompleted` payload is a `CommandResult` (Serial, Kind, Success, Error); the stats show the pending,
completed and failed counts.

A queued Save takes a serialized snapshot of the active cells on the main thread and hands the disk serialization /
atomic write to `WorldCheckpointWriter`'s single jthread. The worker never touches the ECS, the GPU or a script instance.
The snapshot is made of shared immutable sources; a later gameplay edit does not change the copy on its way to disk. One
write in flight; the destructor joins a started write. An IO error keeps the previous file and is returned on completion.
The CPU work of capture and the restore preflight is not preempted yet; because of the source size / component weight
there is no hard frame deadline guarantee.

WorldWorkshop2D/3D: **F5** — queue a save, **F9** — queue a restore. The default file is `world-checkpoint.json` in the
project's folder in the user data; `ZAMIN_WORLD_CHECKPOINT_FILE` is a test/tool override. Both demos turn on RAM capture
on unload. The world panel has the checkpoint path, the source size, the command status, save/restore/reset, adopt UUID
and per-cell runtime entity transform/delete controls. Switching the disk slot is explicit.

`Tests/world_checkpoint_test.py` checks, in isolated projects, the edit/delete/spawn, unload/return and disk restore
oracles in both Players, then the editor wizard, the config link, Play of a generated world and actor restore, with real
GL. `build-review/CheckpointPackage/` keeps this session's evidence.

## World partition v2

World partition v2 builds on the pieces above (the manifest, the worker loader, `WorldStreaming`, the asset budget, the
checkpoints): what changed is *where* cells stream around, *in which order*, *what they cost*, what survives them and
how a world is authored. A `.zworld` is now written as **version 2**: the manifest is the same, its `Streaming` policy
may carry the keys below; a version 1 file loads unchanged with all of them off (and a checkpoint saved for it still
belongs to it).

**Streaming sources.** Cells stream around every enabled, active entity with a
[`StreamingSourceComponent`](Components.md#streamingsourcecomponent) in the anchor scene, plus the points a host
passes with `WorldStreaming::SetSources` (a dedicated server: one per connected player); with none, around the primary
camera (as before), and `SetViewerOverride` (camera tours, tools) still replaces them all. A source's `RadiusScale`
multiplies the load / unload radii, at most `MaxSources` (16) are used, the heaviest first. `GetSources()` returns
the ones the last tick used.

**Priority.** Every cell gets `CellInfo::Priority`: the distance to the nearest source (its radius scale applied)
divided by its `Weight`, multiplied by up to `1 + ViewDirectionWeight` (0 .. 8) for a cell behind the source's forward
axis (−Z in 3D, +X in an XY world; `UseViewDirection`). Lower goes first everywhere: the admission, the worker reads
(`WorldCellLoader::SetPriority`), the builds and imports - a dependency takes the best priority of what needs it, so
the order stays valid - and, under a budget, the evictions (the lowest priority leaves). An admitted cell holds its place
against a candidate up to 10 % better, so a source turning at the edge of a budget does not swap cells back and forth.

**Cancellation.** A cell that stops being wanted before it is active - the source turned back - has its read, build,
staging and uploads stopped (`Stats::Cancellations`, `CellInfo::Cancellations`); hysteresis between `LoadRadius` and
`UnloadRadius` keeps a cell that is merely brushed.

**Budgets and eviction.** With `MeasuredBudgets: true` the `DeclaredCPUBytes` / `DeclaredGPUBytes` budgets count a cell at
the larger of its declared estimate and what it was **measured** at: the heap its entities freed when it last unloaded
(`MemoryStats::GetHeapInUse`, glibc `mallinfo2` - unlike RSS it falls at once) and the tracked mesh / texture bytes it
freed then (or the GPU growth while it built, one build at a time). A cell not measured yet counts at the median of the
measured ones. A cell is **charged** at admission and keeps that charge while admitted, so a later measurement never
pushes the admitted set over a budget (`Stats::BudgetOvershootFrames` stays 0); the next selection uses it. When the
cells in reach do not all fit, the lowest-priority ones are left out and, if loaded, unloaded
(`Stats::PriorityEvictions`). `AccountedCPU` / `AccountedGPU` and their peaks are the budgets' view; `HeapBytes` /
`PeakHeapBytes`, `Residency.Process.Resident` (RSS) and `Residency.RequestedGPUBytes` are the process's. The earlier
`ObservedRSSLimitBytes` / `RequestedGPULimitBytes` / `EvictOnPressure` limits work as before, now evicting by priority.

**Always-loaded layers.** Cells of `AlwaysLoadedLayers` (they need not be in `Layers`) are wanted wherever the sources
are, ranked first (`Priority` −1) and never evicted: a level's persistent part (roads, waystones, quest givers).

**Cell state persistence.** `PersistCellState: true` turns on the capture at unload: a cell's changes - a prop moved,
an entity removed with `RemoveCellEntity`, one adopted with `AdoptEntity` - are kept in RAM as it leaves and it comes back
from that snapshot ([checkpoint state](#checkpoint-state)); `SaveCheckpoint` / a queued `Save` writes them to disk. An
entity that moves into another cell's area stays owned by its cell (ownership is not spatial).

**Physics and navigation follow the cells.** A cell's colliders are created when it is imported and destroyed with its
entities (`PhysicsWorld3D::GetBodyCount` equals the loaded cells' Rigidbody3D count after every step of the large world
test); the navigation mosaic is rebuilt from the active cells' grids as before.

**No hitch over the budget.** The main-thread work is sliced by `MainThreadMilliseconds`: unloads after the first wait
for a frame with time left, builds and imports wait when unloads spent the frame's budget, and an import (one piece: the
cell's entities, bodies, scripts) starts only in a frame with budget left - after 8 frames of waiting in any frame. A
leaving cell is destroyed in one `Scene::DestroyEntities` pass (not one reordering of the scene per entity) and its
capture builds the JSON tree directly (`WorldCheckpoint::Put(json)`, no text round trip). The update's own main-thread
CPU time is `Stats::LastCpuMilliseconds` (ThreadClock - preemption and stolen time are not counted, as in the asset
streaming gates).

**Events.** `WorldCellLoaded` / `WorldCellUnloaded` on the bus (`Subscribe` in C++, payload `WorldStreaming::CellEvent`),
the graph events **Event.WorldCellLoaded / Unloaded** and **World.IsCellLoaded** ([Visual Scripting](VisualScripting.md#world-streaming)),
`WorldStreaming::IsCellLoaded(id)` and `CellAt(position)` for code.

### Editing a partitioned world

**Window → World (cells)** (`Editor/src/Panels/WorldPartitionPanel.cpp`, the engine side `Scene/WorldPartition.h`) opens
the project's `StreamingWorld`. The edit scene is the world's **anchor** (always loaded: cameras, lights, the player);
a cell's root entities and their subtrees live in the cell's own `.zscene`, root transforms local to the cell.

- **Create world from scene** (cell size, XY 2D / XZ 3D): a new `.zworld` (partition v2 policy on) and every root
  entity split into the cell its position falls in - cameras, directional lights, streaming sources, UI canvases,
  audio listeners, sub-scenes and tiled terrains stay in the anchor - each cell written to `Scenes/Cells/Cell_x_z.zscene`,
  the world linked to the project.
- **Load all / Unload all / Load around camera** (the policy's `LoadRadius` around the editor camera) / a click on a
  cell's row: the cell's file is imported into the edit scene (world space) or written back (only when it changed) and
  removed. Loading and unloading start a new Undo baseline.
- **Assign selection / Assign all**: anchor roots move into the cells they stand in (cells are created as needed).
- **Save cells** and **Ctrl+S**: every changed loaded cell is written, each file atomically (a temporary file renamed
  over it); a member that moved into another cell's area migrates there (that cell is loaded first, a missing one is
  added to the manifest); the anchor file is written without the cells. **Play** starts from a copy without them - the
  runtime streams them from their files (unsaved cell changes are not in Play: the viewport says so).
- The **cell overlay** draws every cell's outline in the viewport: loaded (green), changed (orange), on disk (grey); in
  Play by runtime stage. In Play the panel lists the sources, active / wanted / loading cells, loads / unloads /
  cancellations / evictions, the CPU and GPU budgets with their peaks, the heap, RSS-side numbers and the update's CPU
  time, a minimap (cells by stage, sources in white) and every busy cell's stage, priority, CPU / GPU cost and history.

![The World panel in Play: WorldScale streamed around its flying camera, the budgets and the minimap](images/world-partition-play.jpg)

*Projects/WorldScale in Play: the camera (a Streaming Source with the flythrough graph) circles the map; the always-loaded
waystone cell is first (priority −1).*

### The large world: WorldScale, the flythrough and its gates

[`Projects/WorldScale`](../Projects/WorldScale/README.md) is written by `Tools/samples/gen_world_scale.py`: 64 m cells
of a 17 × 17 terrain tile with a static mesh collider (heights from one continuous field, so shared edges are equal),
a packed foliage patch (96 cones / cubes with HLOD) and 32 props (a third with static box colliders), plus an
always-loaded `landmarks` layer (a waystone every 8 cells). The committed copy is the 8 × 8 seed (65 cells, ~2 200
entities, 1.4 MB); `--size 32` writes 1 040 cells and ~35 000 entities (~21 MB) where it is needed. The anchor's camera is
a Streaming Source running `Scripts/Flythrough.zgraph` (format 9).

`ZaminBench --world` flies that camera out along two edges (turning back half way along the first), and diagonally
back, measuring the streaming update's CPU time, loads / unloads / cancellations / evictions, the budgets, RSS, heap
and requested GPU bytes, physics consistency and persistence ([Benchmarks.md](Benchmarks.md#world-streaming-zaminbench---world)).
ctests: `BenchWorldSmoke` (the 8 × 8 seed) and `WorldScaleFlythrough` (the 32 × 32 world, with one and two sources),
both with `--check`.

V2 limits: the measured CPU cost is what the cell's entities free on the main thread - shared caches, pool capacity
and worker allocations are outside it, and a cell is only measured after its first unload; requested GPU bytes are
tracked allocations, not physical VRAM; persistence is in RAM until a checkpoint is saved, and an entity that walks
into another cell stays its first cell's; edit mode loads the cells' files synchronously (the whole 32 × 32 world takes
seconds), and loading / unloading resets the Undo history. HLOD for the cells that are not loaded and the floating
origin came after v2: the next two sections.

## HLOD proxies for unloaded cells

A partitioned world draws its far cells as **HLOD proxies**: every cell of the streamed layers gets one proxy - its
terrain, meshes and packed foliage merged into a single simplified mesh in cell-local coordinates with a baked palette
(`Scene/WorldHLOD.h`). The runtime draws the proxy of every cell within `HLODDistance` of a source that is not active,
and hides it only once the real cell has been imported.

**The bake** (`WorldHLOD::Bake`, deterministic: the same inputs give the same bytes) reads the cell's `.zscene`:

- **Terrain**: the heightfield subsampled on the largest power-of-two stride that keeps the spacing within
  `HLODClusterSize` (8 m by default). The border samples are always kept, so a proxy's edge matches its neighbour's edge
  and the real tile's edge with no crack. Each quad gets the colour of the strongest layer at its corner (the layer
  colour times the mean of its texture).
- **Meshes** (primitives, `.obj` models read on the CPU, glTF / glb models as one box per part, read in the editor):
  each mesh is simplified on its own by vertex clustering. The cluster size is its largest extent x
  `RelativeDetail` (0.5: about two clusters per side), at most `ClusterSize`. Degenerate and repeated triangles go.
  Meshes smaller than `MinObjectSize` (1 m) are left out (they are sub-pixel at HLOD distances). The colour is the
  albedo times the mean of the albedo map (a `.zmat` material asset counts), plus a quarter of the emission.
- **Packed foliage**: one clump pyramid per 16 m square (`FoliageHLOD::Bake`) in the foliage tint.
- **Budget**: when the proxy has more than `HLODMaxTriangles` (4096 by default, WorldScale 1536), the meshes are
  clustered coarser (x1.5, up to five times). After that the smallest meshes are dropped. The terrain and the foliage
  are never dropped. `SourceTriangles`, `SourceObjects` and `SkippedObjects` record what the bake did.
- **Palette**: one RGBA8 entry per distinct colour, at most 64 (more merge into the nearest). It becomes an 8 x 8 tile
  of the runtime's atlas. A vertex's UV points at its entry's texel, and clustering never merges two colours.

**Proxy files.** One file per cell: `Worlds/Main.hlod/<16 hex digits of the cell id>.zhlod`, next to the `.zworld`,
written atomically. It is binary, with format version `WorldHLOD::FormatVersion` (1), a payload hash and two hashes
of what it was baked from:

- `SourceHash`: the cell's scene text, the content of every file it references (textures, models, materials), the
  bake settings and the format version.
- `SceneHash`: the scene text alone.

`WorldHLOD::Inspect` compares a proxy with its cell now: **current**, **stale** (other inputs or another format
version), **missing** or **invalid** (unreadable). The runtime only checks `SceneHash` (on its reader thread). It
counts a stale proxy (`Proxies.StaleProxies`) and still draws it. Another format version, a corrupt payload, an
index out of range or a truncated file are refused.

**In the editor** (Window → World (cells), section *HLOD and floating origin*):

- **Bake HLOD: all / dirty / selected**: *dirty* means missing, stale or unreadable proxies; *selected* means the cells
  of the selected entities. Changed loaded cells are saved first, because the bake reads the files. The bake runs
  about 20 ms per frame with a progress bar.
- **Stats**: proxies current / stale / missing, their triangles against the sources', and the bytes on disk.
- **HLOD distance** and **Rebase distance**, saved into the world definition with *Apply*.
- **Show proxies of unloaded cells**: the edit scene draws the baked proxies of the cells that are not loaded, so the
  whole world is visible while only a few cells are loaded.
- The **HLOD overlay** (*Overlay: HLOD*) colours the cell grid in the viewport and the minimap. In edit mode: blue
  current, orange stale, red missing, purple unreadable, green loaded. In Play: green drawn for real, blue drawn as a
  proxy (light blue while it fades out), grey neither.
- **In Play**: proxies drawn / fading / resident against their budget, swaps, shows and gaps, the floating origin and
  its rebases.

**The export cooks the proxies**: `EditorBuild` bakes the missing and stale ones (`WorldHLOD::Cook`; a failure is a
warning) and `<world>.hlod/` is always included in the package; the exported Player logs its proxies with
`ZAMIN_PLAYER_STATS` ("World HLOD: N proxies available, ... drawn"; ctest `WorldHLODExport`). `ZaminBench --world`
cooks them headless.

**At runtime** (`WorldHLODRuntime`, owned by `WorldStreaming` when `HLODDistance > 0`):

- **Reads**: proxies within `HLODDistance` of a source are read on a background thread, the nearest first, at most 16
  in flight, and dropped beyond 110 % of the distance.
- **Uploads**: at most `HLODMaxUploadsPerFrame` (4) per tick go into one `WorldHLODBatch`: one vertex / index buffer,
  one 1024 x 1024 palette atlas (an 8 x 8 tile per proxy). The CPU copy is dropped after the upload.
- **Budget**: `HLODMaxResidentBytes` (64 MiB) of GPU data, or CPU data while a proxy waits for its upload. The
  farthest proxies go first. The proxies are not charged to the cells' CPU / GPU budgets.
- **Swap**: a resident proxy is drawn whole while its cell is not active (also in the tick the cell unloads). It fades
  out with a 16-step screen-door dither over `HLODFadeSeconds` once the cell is active, then hides. `Proxies.Swaps`
  and `Proxies.Shows` count these.
- **Gaps**: `Proxies.GapFrames` / `GapCells` count the ticks where a cell in reach that was drawn in the last tick
  (for real or as a proxy) is drawn by neither. This happens when a proxy is missing or the budget evicted it. The
  flythrough gates it at 0.
- **Drawing**: `Renderer3D::SubmitWorldHLOD` draws the batch, set on the anchor scene. Each visible proxy is tested
  against the camera frustum, then each crossfade step is one `glMultiDrawElements` with the lit mesh shader, with no
  shadow. `RenderStatistics::WorldHLODProxies`, `WorldHLODTriangles` and `WorldHLODDraws` count them. The foliage LOD
  debug view draws the proxies flat blue.
- **Without a GL context** (tests, a dedicated server) everything but the batch runs.

![WorldScale in Play: the cells around the camera loaded, the far ones drawn as HLOD proxies](images/world-hlod-far.png)

*The 8 x 8 WorldScale seed in Play with the HLOD overlay: the cells near the flying camera are loaded (green outlines:
their props, foliage and terrain), and the cells beyond are drawn as their proxies (blue outlines), out to 640 m.*

## Floating origin

A world tens of kilometres across loses float precision: at 50 km a `float` steps in 3.9 mm, so a body integrated at
60 Hz or a camera moved a millimetre a frame jitters or stops. With `FloatingOriginDistance` (`.zworld` version 3,
0 = off), the world rebases when the first streaming source is farther than that from the scene's (0, 0, 0) on the
world's axes. `WorldStreaming::Rebase` moves the origin to the source, snapped to whole cells, so cell corners stay
exact. Everything is then moved back at once (`Scene::ShiftOrigin`), in every loaded scene and in the cells staged but
not yet imported:

- the root entities' transforms (children follow; screen-space UI stays);
- the Jolt bodies and characters (`PhysicsWorld3D::ShiftOrigin`: velocities and sleep kept, nothing woken);
- the Box2D bodies (`b2World::ShiftOrigin`);
- world-space particles and their trails;
- the audio sources' and listeners' last positions (no Doppler jump);
- the runtime navigation grids (`NavGrid::Translate`, revision bumped);
- the agents' destinations, paths and traversal points, and the obstacles' carved shapes;
- patrol targets and points, and a 2D camera follow's last target and bounds;
- the HLOD batch (its model matrix).

The world navigation mosaic is then rebuilt.

- **Coordinates**: positions `WorldStreaming` takes and returns are world positions (the sources from
  `SetSources`, the viewer override, `CellAt`, the manifest). The scenes' positions are local:
  `world = local + GetOrigin()` (`ToWorld` / `ToLocal`). A cell is placed at its corner minus the origin, and its
  capture at unload stores cell-local positions, so persistence survives any number of rebases.
- **Scripts**: `WorldOriginShifted` on the bus (C++: `Subscribe`, payload `WorldStreaming::OriginEvent { Delta, Origin }`,
  double precision); the graph nodes **Event.WorldOriginShifted** (Delta, Origin) and **World.GetOrigin**
  (`.zgraph` format 10, [Visual Scripting](VisualScripting.md#world-streaming)). A script that keeps world positions in
  variables subtracts Delta, or computes scene positions as world minus World.GetOrigin, as WorldScale's
  `Flythrough.zgraph` does. `World.IsCellLoaded` takes a scene position.
- **Stats**: `Stats::Origin`, `Rebases`, `LastRebaseMilliseconds` and `PeakRebaseMilliseconds`. A rebase runs inside
  the streaming update, so its time is in the update's CPU time and the flythrough's hitch gate.
- **Precision** (`FloatingOriginPrecisionAt50KilometresWithAndWithoutRebasing`): a body drifting at 0.37 m/s for 2 s
  at 50 km ends centimetres off without rebasing and less than 0.1 mm off with it. A transform moved 1 mm a frame for
  1000 frames moves 0 m at 50 km and 1 m near the origin.

`gen_world_scale.py --origin 50000` writes the WorldScale world 50 km out. `WorldScaleFlythrough` flies it with
rebasing every 1024 m.

**Limits:**

- HLOD has one level: no 2 x 2 / 4 x 4 cluster proxies, so far cells cost one proxy each; the multi-draw keeps the
  draw calls at one per fade step.
- The crossfade dithers only the proxy: the real cell appears whole and the proxy dithers out over it.
- glTF / glb models become boxes, and only in the editor's and the export's bake.
- Material colours are averaged: no baked texture atlas or normal maps.
- The runtime's staleness check is the scene text only, so a stale proxy is still drawn.
- Cell state changed at runtime (persistence) is not in the proxy.
- The batch is placed again from the files when the origin travels 8 km from its anchor.
- Floating origin: world-space values inside other components are not moved, except the ones listed above.
- A joint held to a world point keeps that point.
- Network snapshots carry each process's local positions: a networked game keeps `FloatingOriginDistance` at 0.
- The editor's edit mode does not rebase.
