# Brookside2D

A pixel-art meadow by a brook: a 28 x 16 tilemap, trees, bushes, lanterns and a fence, a pond and a flagstone plaza seen
through holes in the tilemap, and a hero walking the long path. Its content is authored asset files imported through the
editor's normal import path, with their import settings (`.zmeta`) - nothing is generated at load time:

| Asset | What it is |
|---|---|
| `Sprites/Tiles/*.png` | 18 hand-drawn 16 px tiles (grass, flowers, path pieces, stone kerbs) |
| `Sprites/Tiles.zatlas` -> `Tiles.atlas.png` | a grid atlas (6 columns) the editor builds from them: the tilemap's tileset |
| `Sprites/Props/*.png` | 11 hand-drawn props (tree, bush, rock, lantern, signpost, fence, log, reeds ...) |
| `Sprites/Props.zatlas` -> `Props.atlas.png` | a packed atlas of the props; every prop sprite draws a frame of it |
| `Sprites/hero.png`, `Animations/hero_walk.zsanim` | the hero's four walk frames (named frames in the `.zmeta`) and the walk clip |
| `Textures/Pond/water-*.png`, `Textures/Plaza/flagstones-*.png` | 64 px PBR maps: albedo (sRGB), tangent normal, metal-roughness (G roughness) |
| `Materials/Pond.zmat`, `Materials/Plaza.zmat` | PBR materials on the two planes under the tilemap, lit by the sun and two point lights |
| `Audio/brook.wav` | a looping brook sound (AudioSource, play on start) |
| `Scripts/HeroWalk.zgraph` | Visual Script: the hero walks the path and wraps around |

Pixel-art assets use nearest filtering without mipmaps; the orthographic camera shows 15 tiles (3 screen pixels per art
pixel at 720 p). The atlas pages are rebuilt by the editor whenever a source sprite changes; the export cooks every
texture (BC3 / BC1) and leaves the atlas sources out.

`Tests/content_roundtrip_test.py` imports every asset, edits import settings, a material and the placement in the editor
with Undo / Redo, saves, exports and runs the export against `Tests/Reference/ContentRoundtrip/Brookside2D.png`
(docs/Testing.md, Content roundtrip).
