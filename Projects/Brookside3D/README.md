# Brookside3D

A clearing with a stone well, crates and a lamp post on a terrain of grass, dirt and rock, with grass tufts, bushes,
boulders and flower sprites around it, orbited by a Visual Script camera. Its content is authored asset files imported
through the editor's normal import path, with their import settings (`.zmeta`) - nothing is generated at load time:

| Asset | What it is |
|---|---|
| `Terrain/clearing-height.png` | a 65 x 65 16-bit heightmap, imported into the terrain with the terrain panel's *Heightmap import* |
| `Textures/Terrain/{grass,dirt,rock}-{albedo,normal,orm}.png` | 128 px terrain layers: albedo (sRGB), tangent normal, ORM mask (R occlusion, G roughness, B metallic) |
| `Models/Well.gltf`, `Crate.gltf`, `Lamp.gltf` (+ `.bin`) | hand-built glTF 2.0 models; the well has three parts (stone, water, wood) |
| `Models/Rock.obj`, `Models/Foliage/Bush.obj`, `BushFar.obj` | hand-built OBJ meshes (boulders, bush foliage with a far LOD) |
| `Models/Foliage/GrassTuft.gltf`, `GrassTuftFar.gltf` | grass cards (alpha cut out, `Textures/Foliage/grass-blades.png`) with a far LOD |
| `Textures/Props/{crate,stone,iron}-*.png` | 128 / 64 px PBR maps: albedo, normal, metal-roughness (G roughness, B metallic: the crate's iron corners) |
| `Materials/*.zmat` | Crate, Stone, Iron, Rock, Water (normal-mapped, glossy) and LampGlass (emissive) |
| `Sprites/Flowers/*.png` -> `Flowers.zatlas` -> `Flowers.atlas.png` | four flower sprites packed into an atlas with mips; ten world-space sprites draw its frames |
| `Audio/wind.wav` | a looping wind sound |
| `Scripts/Orbit.zgraph` | Visual Script: the camera circles the well |

The terrain's two foliage layers (900 grass tufts, 36 bushes) use packed foliage with near / far model LODs. The export
cooks every texture to BC1 / BC3 mip chains (BC5 for a texture whose import settings ask for it) and leaves the atlas
sources and the heightmap out.

`Tests/content_roundtrip_test.py` imports every asset, edits import settings, a material and the placement in the editor
with Undo / Redo, saves, exports and runs the export against `Tests/Reference/ContentRoundtrip/Brookside3D.png`
(docs/Testing.md, Content roundtrip).
