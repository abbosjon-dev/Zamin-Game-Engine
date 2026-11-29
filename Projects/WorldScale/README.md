# WorldScale

A large streamed 3D world for world partition v2 ([docs/Terrain.md](../../docs/Terrain.md#world-partition-v2)):
every 64 x 64 m cell is its own scene - a terrain tile with a mesh collider, a packed foliage patch and 32 props -
streamed around the camera (a **Streaming Source**) with view-direction priority, measured CPU / GPU budgets with
eviction by priority, cell-state persistence and an always-loaded `landmarks` layer (the blue waystones).

The committed copy is the 8 x 8 seed (64 cells, ~2 200 entities). The large one is generated where it is needed:

```bash
python3 Tools/samples/gen_world_scale.py --size 32 --out /tmp/w   # 1024 cells, ~35 000 entities, ~21 MB
build/bin/ZaminBench --world --project /tmp/w/WorldScale            # the flythrough benchmark
```

Open it in the editor, **Window → World (cells)**: load cells around the camera, edit, save (each changed cell file
is written atomically), press Play to stream it. Everything here is written by `Tools/samples/gen_world_scale.py`;
regenerate rather than edit by hand.
