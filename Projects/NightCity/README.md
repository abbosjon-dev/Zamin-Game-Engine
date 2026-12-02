# Night City — the large-scene stress sample (3D)

![Night City](Thumbnail.jpg)

A dense night city - 16 x 16 blocks of towers and walls around closed courtyards with props in them, 1 598 street lamps
and 359 neon spots - and a camera that flies along the streets at 20 m/s with sharp turns at the crossings. It exists to
put the renderer's large-scene features under stress: **clustered lights** (every lamp lights the city, a pixel adds only
the lights of its cluster) and **occlusion culling** (the blocks behind the next towers and the courtyards are not drawn) -
[docs/Rendering.md](../../docs/Rendering.md#clustered-lights-and-occlusion-culling).

## Running

| How | Command |
|---|---|
| Editor | `./build/bin/ZaminEditor Projects/NightCity`, then Play (the city is built when the game starts) |
| Game | `./build/bin/ZaminPlayer Projects/NightCity` |
| Benchmark | `Tests/large_scene_bench.sh` (`ZaminBench --large-scene`: the same city) |

## Keys

| Key | What |
|---|---|
| Space | stop / go on |
| O | occlusion culling off / on |
| L | the light cluster heatmap |
| B | the occlusion boxes (red: hidden, green: tested and drawn) |

In the editor, *Window > Render graph* (its *Light clusters and occlusion* section) and the Statistics window show the
numbers: lights in view, references, the longest cluster list, meshes tested and culled.

## The code (C++ only)

- `Source/CityLayout.h` - the layout (header-only, deterministic): `BuildCity` and the fly-through `CityCameraAt`. The
  engine's render tests (`OcclusionCity`) and `ZaminBench --large-scene` include it too.
- `Source/NightCity.cpp` - `CityDirector` (builds the city, flickers the lamps, the keys) and `CityFlythrough` (the
  camera).
