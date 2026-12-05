The oldest file of every versioned format the engine reads, opened together by `OldestFormatsOpenInOnePlace`
(`Tests/OldestFormatTests.cpp`, [Migration.md](../../../docs/Migration.md#tests)).

| File | Format and version |
|---|---|
| `Project.v0.zproject` | project v0: flat keys, build scenes as path strings |
| `Prefab.v0.zprefab` | entity set v0: no `"Version"` |
| `Graph.v1.zgraph` | visual graph format 1 |
| `World.v1.zworld` | world definition v1: no partition, HLOD or origin keys |
| `Material.v1.zmat`, `SpriteClip.v1.zsanim`, `PropertyClip.v1.zanim`, `SpriteAtlas.v1.zatlas`, `TerrainTileSet.v1.zterrain` | version 1 of each |
| `AssetRegistry.v1.json` | the registry snapshot v1 |
| `NavBake.v1.znav` | baked navigation v1 (a copy of Showcase3D's `Squad3D.znav`) |
| `Checkpoint.scene5.json` | a world checkpoint of `World.v1.zworld` (scene v5 inside) |
| `Graph.v2.zgbc` | `Graph.v1.zgraph` cooked (format 2); refused with "export the game again" once the node catalogue changes |
| `SceneCache.v1.zsceneb` | the binary scene cache of `../Scenes/LegacyV0.zscene` (format byte 1) |
| `CookedTexture.v1.ztex` | a single-level cooked texture (format 1), 4x4 RGBA, byte i = i * 17 |
| `CookManifest.json` | a cook manifest of version 1 (no chain fields) |
| `Plugin.abi1.zplugin` | a plugin manifest for plugin engine ABI 1 |

The scene v0 file and the game save / transfer v1 files are the existing fixtures in `../Scenes` and `../GameSaves`.

Do not regenerate or change these files: they keep the old formats. A change that cannot read one of them any more
breaks the migration path. A new versioned format adds its oldest file here and an entry in the test.
