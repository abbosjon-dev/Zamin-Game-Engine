# Zamin Engine: rendering (graphics)

This guide explains how Zamin draws an image and how to control it: cameras, 2D (sprites, atlases and 9-slice, sorting
layers, tilemaps, 2D lighting, pixel-perfect, parallax), 3D (meshes and models, PBR materials and `.zmat` assets,
transparency, lights, shadows, sky and HDRI, fog), post-processing, the particle system, performance (culling,
instancing, render scale, quality levels), the editor's view modes, statistics and tests — in the editor and in C++
scripts.

Terrain: GPU albedo/normal/ORM layers, painting, the control cache and patch LOD — [the Terrain guide](Terrain.md).

The components' full fields: [Components.md](Components.md#2-rendering) (rendering), [lights](Components.md#3-lights),
[effects and 2D helpers](Components.md#7-effects-and-2d-helpers). Animation (sprite clips, tint, property clips,
skeletons) — [Animation.md](Animation.md), the screen UI — [UI.md](UI.md). The examples assume
`#include <Zamin/Zamin.h>` and `using namespace Zamin;`.

![The material gallery](images/rendering-material-gallery.jpg)

*Showcase3D `Scenes/MaterialGallery.zscene` (player): PBR and standard materials, a Cutout grille and leaves, a
transparent sphere and windows, emission + bloom, two-sided surfaces.*

Contents:

1. [Overview](#1-overview)
2. [Cameras](#2-cameras)
3. [2D: sprites, circles, text](#3-2d-sprites-circles-text)
4. [2D: sorting layers, tilemaps, parallax](#4-2d-sorting-layers-tilemaps-parallax)
5. [2D lighting and the pixel-perfect camera](#5-2d-lighting-and-the-pixel-perfect-camera)
6. [3D: meshes, models, import](#6-3d-meshes-models-import)
7. [Materials](#7-materials)
8. [Transparency and surface types](#8-transparency-and-surface-types)
9. [Lights](#9-lights)
10. [Shadows](#10-shadows)
11. [Sky, HDRI, ambient light and fog](#11-sky-hdri-ambient-light-and-fog)
12. [Post-processing](#12-post-processing)
13. [The particle system](#13-the-particle-system)
14. [From a script: color, effects, camera](#14-from-a-script-color-effects-camera)
15. [Performance and quality levels](#15-performance-and-quality-levels)
16. [In the editor: view modes, gizmos, statistics](#16-in-the-editor-view-modes-gizmos-statistics)
17. [Sample scenes](#17-sample-scenes)
18. [Common problems](#18-common-problems)
19. [Tests and benchmarks](#19-tests-and-benchmarks)
20. [Short API reference](#20-short-api-reference)

---

## 1. Overview

- **Graphics API** — OpenGL 4.1 core, behind an RHI abstraction layer (`Renderer`, `RenderCommand`, `RendererAPI`).
  Its context (version, MSAA, sRGB, debug context): *Project settings > Graphics*
  ([ProjectSettings.md](ProjectSettings.md#6-graphics-the-opengl-context)).
- **Who draws** — the scene's **main camera** (`CameraComponent::Primary`). In the game a scene without a main camera
  is not drawn (tests and headless runs rely on this). The editor viewport shows the scene from the editor camera.
- **Frame graph**: every view's frame runs as a [render graph](#the-render-graph) of passes (shadows, opaque, sky,
  transparent, 2D, temporal AA, post-processing, overlays); *Window > Render graph* shows it.
- **Frame order** (player): the scene — 3D (sun shadows, opaque meshes, the sky, transparent surfaces, 3D particles),
  2D (sprites, circles, text, tilemaps, 2D particles — in sorting order) and the screen UI — is drawn into an HDR
  buffer; then **post-processing** (bloom, SSAO, exposure, tonemapping, color, FXAA ...), **debug drawing** over it
  (with the scene's depth), the scene transition (fade) and the player's gamma / brightness. With a pixel-perfect
  camera the UI is drawn after post-processing, at screen size.
- **Renderers**: `Renderer2D` (batched drawing: quads, circles, lines, text — `DrawQuad`, `DrawCircle`, `DrawLine`,
  `DrawString`), `Renderer3D` (PBR meshes, shadows, the sky — `SubmitMesh`), `ParticleRenderer` (instanced
  billboards), `PostProcessor`. Game code usually does not call them — components and scene settings are enough.
- **Scene settings** (*Window > Scene settings*, `SceneSettings`, in the scene file): *Environment* (sky, HDRI,
  ambient, exposure, fog), *Sky gradient and sun*, *Rendering* (render scale), *Shadows*, *Post-processing*,
  *2D lighting*. From a script: `GetScene().GetSettings()`.

---

## 2. Cameras

The **Camera** component (`CameraComponent`): `Camera` (`SceneCamera` — **Perspective** or **Orthographic**: field of
view / orthographic size, near / far), `Primary`, `FixedAspectRatio`, `ClearColor` (the background when no sky is
drawn), `Shake`, `PixelPerfect`. To create one: *Object > Camera > Perspective (3D)* / *Orthographic (2D)*. With several
cameras the first one that is `Primary` and active (`SetActive`) draws — cameras can be switched by enabling /
disabling their objects.

```cpp
auto& cam = GetComponent<CameraComponent>();
cam.Camera.SetProjectionType(SceneCamera::ProjectionType::Orthographic);
cam.Camera.SetOrthographicSize(12.0f);      // the view height, in world units
cam.Camera.SetPerspectiveVerticalFOV(glm::radians(50.0f));
```

**Camera 2D Follow** (`Camera2DFollowComponent`) — the camera moves smoothly after its target, after physics and the
scripts: `Offset`, separate smoothing on x / y (`Damping`, in seconds — independent of the frame rate), a dead zone
(`DeadZone`), look-ahead in the direction of movement, world bounds (the camera view does not leave the rectangle), a
jump to the target at the start. The editor draws the dead zone and the bounds. From a script:
`SetCameraTarget(entity)` (adds the component to the main camera), `SetCameraTarget(entity, true)` — jump at once.

**Shake** — `ShakeCamera(intensity, duration, frequency)`: a trauma model — the strength adds up (at most 1) and fades
over the duration, the offset is smooth noise following the camera component's `Shake` settings (the largest offset /
rotation); only the image shakes — the transform, follow and physics do not change; with the same seed it repeats
exactly. `StopCameraShake()`. In the inspector a "Test" button during play.

```cpp
ShakeCamera(0.3f);               // a small hit
ShakeCamera(1.0f, 1.2f, 25.0f);  // an explosion
```

Screen and world: `GetMousePosition()`, `GetViewportSize()`, `GetMouseWorldPosition()` (2D: the z = 0 plane),
`ScreenToWorld(screen, depthZ)`, `ScreenPointToRay(screen)` / `GetMouseRay()` (3D picking, [Core.md](Core.md#4-geometry-aabb-sphere-ray-plane)).

---

## 3. 2D: sprites, circles, text

**Sprite Renderer** (`SpriteRendererComponent`): `Color`, `TexturePath` (or an atlas frame `SpriteName`), `DrawMode`:

| Mode | What |
|---|---|
| `Simple` | the texture is stretched with the transform scale |
| `Sliced` (9-slice) | fills a `Size` (units) rectangle without stretching the corners (border px / `PixelsPerUnit`) — panels, frames |
| `Tiled` | the edges and the middle repeat |

`PixelArt` (crisp pixels), `FlipX` / `FlipY`, `Lit` (affected by 2D lights), sorting layer and order. When leaving the
Simple mode the scale moves into `Size` automatically. Effects (*Sprite Renderer > Effects*): a hit flash
(`FlashColor`, `FlashAmount`; `Flash` in scripts) and an outline (`OutlineColor`, `OutlineThickness` — around the
image's visible pixels; `SetOutline`). To create one: *Object > 2D > Sprite*, or drag an image into the viewport.

**Sprite atlas** — *Window > Sprite editor* (or the scissors button in the image inspector / on the Sprite Renderer):
slicing a texture by a grid (cell size or column / row count, offset, padding, skipping empty cells, a name prefix),
drawing a new frame with the mouse, each frame's name, rectangle, pivot and 9-slice borders. The frames are stored in
the image's `.zmeta` file (`"Sprites"`) — the image itself becomes the atlas. From a script: `SetSprite("idle")`,
`PlaySpriteSequence("run")` (`run_0`, `run_1` ...), `GetSpriteSheet()`.

**Slicing by alpha** — the Sprite editor's **Auto (by alpha)** method makes one frame per island of visible pixels
(8-connected, alpha above the threshold), joins islands nearer than the merge distance (a sword and its hilt), skips
dust below the smallest size and orders the frames row by row, left to right (`SpriteSheet::SliceAlpha`). Slicing again
with **Replace** keeps references: a new frame that covers mostly the same pixels as an old one (intersection over
union at least 0.5) takes its name, pivot and 9-slice borders, so Sprite Renderers, tilemaps and clips that name it keep
working (`SpriteSheet::KeepReferences`).

**Sprite atlas assets (`.zatlas`)** — right-click a folder in the content browser → **Create sprite atlas**: every image
of the folder (or the frames of a sliced sheet in it) is packed into one page, `<folder>.atlas.png`, with a frame per
sprite named after its file. The page is an ordinary texture whose `.zmeta` holds the frames, so it is used like any
sprite sheet: a Sprite Renderer's texture is the page and its sprite the frame name; a Sprite Animation / `.zsanim` clip
plays frame names (the atlas inspector's **Create clip** makes one from a numbered sequence such as `gem_0`, `gem_1`
...); with **Grid (tileset)** the sprites (all one size) go in name order, `Columns` per row, without padding, and the
page is a Tilemap tileset whose tile *i* is frame *i* (the Tilemap inspector's **Use the atlas grid** sets its columns
and rows). The packer (`AtlasPacker`, `Asset/TextureAtlas.h`) is MaxRects with the best-short-side rule, deterministic
(sorted by size and name, never by file order), with per-image padding filled by **bleed** (the edge pixels repeated -
or, for tiling terrain layers, the opposite edge) and **mip-safe** levels: placements aligned to 2^n px so that the
2x2 box mips down to level n never mix two sprites. A source saved again on disk (a paint program, a reimport) makes the
editor pack the page again: the page keeps its UUID and frames of the same name keep the pivots and borders edited in
the Sprite editor. The atlas's source folder is not referenced by the game, so an export leaves it out; the export's
cook re-packs a page whose sources changed since it was built ([BuildAndExport.md](BuildAndExport.md#texture-cook)).
V1 limits: one page per atlas (a folder that does not fit a page of the chosen size is refused), no rotation or
polygon trimming of sprites.

**Circle Renderer** — a circle or a ring (`Thickness`, `Fade`). **Text** — text in the world (without a UI Transform;
UTF-8, alignment, wrapping — [UI.md](UI.md#6-text)). Both take a sorting layer and order.

**Image import settings** (select an image in the content browser → inspector): filter (smooth / pixel), wrap (repeat
/ clamp / mirror), mipmaps, sRGB (off — linear data, for example a mask or a normal map); **Apply** writes to the
`.zmeta` and the image reloads at once. The inspector shows the image in its R / G / B / A channels, with the pixel
value, the GPU format and the video memory.

---

## 4. 2D: sorting layers, tilemaps, parallax

**Sorting layers** (*Project settings > Tags and layers*): a list of named layers — their order is the drawing order.
Sprites, circles, text, tilemaps and particles choose a layer (`SortingLayer`) and an order within the layer
(`SortingOrder`); the drawing order: the layer, the order, then the distance from the camera. Objects remember the layer
by ID (renaming does not break anything). **Sort by Y** (the layer's "Y" mark, top-down games): within the layer Y comes
first — higher means further back; the sort point is the pivot (the feet), and parts under a parent in the same layer
are drawn together with the parent's Y.

**Tilemap** (`TilemapComponent`) — a tiled level from a tileset: layers (visibility, collision, order, opacity),
auto-tile rules (4 / 8 neighbours), animated tiles, painting in the editor (*Window > Tile palette*; brush `B`,
rectangle `R`, fill `G`, eraser `E`, picker `I`). Drawing goes in chunks of 16x16 tiles, and invisible chunks are culled
(`TilemapChunkSize`). Details: [Components.md](Components.md#tilemapcomponent).

**Parallax** (`ParallaxComponent`) — the object (with its children) moves with the game camera by `Factor` (0 — normal,
1 — fixed on the screen, negative — foreground), `RepeatX` / `RepeatY` — the sprite fills the visible area endlessly.
The transform does not change (no effect on physics or scripts); in the editor *View > Parallax (with the editor
camera)* shows it with the editor camera too.

---

## 5. 2D lighting and the pixel-perfect camera

**Light 2D** (`Light2DComponent`): `Type` — `Point` or `Spot` (along the object's +X axis: `SpotAngle`,
`SpotSoftness`), `Color`, `Intensity`, `Radius`, `InnerRadius`, `Falloff`, flicker (`Flicker`, `FlickerSpeed` —
torches, campfires). Only sprites and tilemaps marked **Lit** are lit (the nearest 32 lights;
`Light2DMath::MaxLights`). The scene's 2D ambient light — *Scene settings > 2D lighting* (`Lighting2D.AmbientColor`,
`AmbientIntensity`; white x 1 — a Lit renderer looks normal even without lights). The editor draws the radius / cone of
the selected light.

**Pixel-perfect camera** (orthographic camera > **Pixel-perfect**, `PixelPerfectSettings`): `PixelsPerUnit` and a
reference size (`ReferenceResolution`, for example 320 x 180) — the zoom is the largest whole number at which that size
fits; `UpscaleRenderTarget` — the scene is drawn at the art size and enlarged with crisp pixels (while the UI is drawn
at screen size, sharp); `SnapCamera`, `SnapSprites` — onto the pixel grid. Sample: Platformer2D
`Scenes/TopDown2D.zscene` (a village at night: sort by Y, lanterns, campfire and crystal lights, tint animations, an
auto-tile path, a 9-slice HUD).

---

## 6. 3D: meshes, models, import

**Mesh Renderer** (`MeshRendererComponent`): a primitive (`Type`: `Cube`, `Sphere`, `Plane`, `Cylinder`, `Cone`) or a
model (`ModelPath`: `.gltf`, `.glb`, `.obj`), a material, `CastShadows`, `MorphWeights`. To create one: *Object > 3D >
Cube / Sphere / Plane / Cylinder / Cone / Model (glTF / OBJ)* or drag a model file into the viewport.

**glTF 2.0** — several meshes, PBR materials, embedded textures, skins and animations
([Animation.md](Animation.md#5-skeletal-animation-and-the-animator)), morph targets; `alphaMode` (MASK / BLEND),
`alphaCutoff`, `doubleSided`, `KHR_materials_unlit`, `emissiveFactor`, `KHR_materials_emissive_strength` are read.

**Model import settings** (the model's `.zmeta`, the asset inspector): scale (cm → m), the up axis (Y / Z — rotated
together with the skeleton and animations), flipping UVs, cutting clips. The inspector has a rotating 3D view, the
submeshes, the materials and the related files (missing ones in red). When the file changes outside (the `.bin` buffer
too) it updates in the scene at once.

---

## 7. Materials

An **embedded material** (`MeshRendererComponent::Mat`) or a **material asset** (`.zmat`, `MaterialPath`;
`SubmeshMaterials` for a model's parts). An asset is one file and one shared object (`MaterialLibrary`): every object
that uses it is the same.

| Property | Meaning |
|---|---|
| `Shader`: `Lit` / `Unlit` | PBR lighting, or just color x texture + emission (lights and shadows have no effect) |
| `BlendMode`: `Opaque` / `Cutout` / `Transparent`, `AlphaCutoff`, `DoubleSided` | [section 8](#8-transparency-and-surface-types) |
| `Albedo` (RGBA), `AlbedoMap` | the base color and texture |
| `Metallic`, `Roughness`, `MetalRoughMap` | metalness (0 — dielectric, 1 — metal), roughness (0 — mirror, 1 — matte) |
| `NormalMap`, `NormalStrength` | the surface relief |
| `Emission`, `EmissionStrength`, `EmissiveMap` | emission — HDR: a result above 1 glows in a scene with bloom on |
| `Tiling`, `Offset` | texture tiling and offset |

A `.zmat` file (`Projects/Showcase3D/Assets/Materials/Bricks.zmat`, shortened):

```json
{
  "Version": 1, "Shader": "Lit", "BlendMode": "Opaque", "AlphaCutoff": 0.5, "DoubleSided": false,
  "Albedo": [0.9, 0.9, 0.9, 1], "AlbedoMap": "Textures/bricks.png", "AlbedoMapUUID": "a606cee7830b630a",
  "NormalMap": "Textures/bricks_normal.png", "NormalStrength": 1.2,
  "Metallic": 0.0, "Roughness": 0.95, "Emission": [0, 0, 0], "EmissionStrength": 0.0,
  "Tiling": [10, 10], "Offset": [0, 0]
}
```

**In the editor**: right-click in the content browser → **New material** (the default or one from the library: metal,
brushed metal, gold, copper, plastic, rubber, wood, glass, ceramic, concrete, neon, water — `MaterialPresets`; the
procedural textures are written once to `Assets/Materials/Standard/Textures/`). The **material editor** in the
inspector: a rotating preview (sphere / cube / plane / cylinder, with the scene's HDRI), changes show in the scene at
once, **Save** / **Cancel**. Drag a `.zmat` onto a mesh in the viewport — it shows on that mesh before you drop it;
dropped with `Shift` onto a model of several parts it asks which part gets it. In the model inspector, exporting glTF
materials to `.zmat`; turning an embedded material into a `.zmat` with one button. `.zmat` thumbnails (on a sphere) in
the content browser and in fields.

**From a script** — a material **instance** changes only this object; the shared asset and the other objects do not
change (it is gone when the game stops):

```cpp
// Showcase3D TowerBuilder: every brick paints its own instance of the shared Clay.zmat by its floor.
if (Ref<MaterialAsset> material = GetMaterial(clone))
    material->SetColor(glm::mix(BottomColor, TopColor, t));

GetMaterial()->SetEmission({ 1.0f, 0.5f, 0.1f }, 4.0f);   // this object glows
GetMaterial()->SetOpacity(0.5f);
GetMaterial(2)->SetRoughness(0.2f);                       // the model's part 2
SetSharedMaterial("Materials/Red.zmat");                  // another asset (the instances are dropped)
ResetMaterial();                                          // the shared material again
Ref<MaterialAsset> shared = GetSharedMaterial();          // shared: changing it changes EVERY object
```

Quick edits of a `MaterialAsset`: `SetColor`, `SetOpacity`, `SetEmission`, `SetEmissionColor`, `SetEmissionStrength`,
`SetMetallic`, `SetRoughness`, `SetTiling`, `SetOffset`, `SetAlbedoMap`, `SetEmissiveMap`, `SetSortPriority`. The
embedded material can also be changed directly: `GetComponent<MeshRendererComponent>().Mat.Albedo = ...` (Showcase3D
`SleepTint3D`, `TriggerGlow3D`). When the file or its textures change outside, it reloads in place.

---

## 8. Transparency and surface types

| `BlendMode` | How it is drawn |
|---|---|
| `Opaque` | alpha is ignored |
| `Cutout` | pixels whose alpha (color x texture) is below `AlphaCutoff` are not drawn; the shadow has the same holes (leaves, grilles) |
| `Transparent` | after the opaque scene and the sky: first by the material's **priority** (`SetSortPriority`, -100 ... 100 — larger on top), then back to front by the distance of its bounds' center from the camera; no depth is written, premultiplied alpha, casts no shadow |

With **Keep reflections** on, reflections and highlights do not fade with alpha (glass). **Two-sided**
(`DoubleSided`): the back side is lit with the flipped normal (a two-sided transparent surface — first the inner side,
then the outer one); when off, back faces are culled (correct for mirrored objects with a negative scale too). In old
scenes a color with alpha below 1 becomes `Transparent` automatically. *View > Transparency order* writes the draw
number, distance and priority over every transparent surface in the viewport. Sample: Showcase3D
`Scenes/MaterialGallery.zscene`.

---

## 9. Lights

| Component | What | Limits |
|---|---|---|
| **Directional Light** (`DirectionalLightComponent`) | the sun: parallel rays in the object's -Z direction; `Color`, `Intensity`, `CastShadows` | up to 4 at once (`Renderer3D::MaxDirectionalLights`); only one casts shadows — the first in scene order with "Shadows" on (the main sun; the sun disc in the sky follows it too) |
| **Point Light** (`PointLightComponent`) | from a point in every direction: `Color`, `Intensity`, `Radius`; `CastShadows`, `ShadowPriority`, `StaticShadow` | up to 4 096 point and spot lights together (`Renderer3D::MaxLocalLights`), clustered; shadows off by default, at most `ShadowSettings::LocalLights` (8) shadowed a frame ([local light shadows](#local-light-shadows)) |
| **Spot Light** (`SpotLightComponent`) | a cone along -Z: a soft falloff between `InnerAngle` .. `OuterAngle`, `Range`; the same shadow fields | within the same 4 096 and the same shadow budget |

Point and spot lights are **clustered** ([below](#clustered-lights-and-occlusion-culling)): a pixel adds only the lights
of its cluster, so hundreds to a few thousand lights cost what reaches each pixel, not their number. With more than
4 096, the ones that affect the camera most are chosen (strength x color; x (radius / distance)² when the camera is
outside the light's radius) — a strong light far away can win over a weak one nearby. An inactive light takes
no slot. The inspector writes every sun's role ("Casts no shadow: '...' casts it"), the Statistics window — the main
sun and the lights used. From a script: `GetScene().CollectLights(viewPosition)` (`LightSet`). The editor draws the
selected point light's radius and the spot cone. To create one: *Object > Light > Sun (directional) / Point / Spot
(cone)*. Samples: Showcase3D `Scenes/Lights.zscene` (29 lights), `Scenes/Sunset.zscene` (3 suns), `Projects/NightCity`
(1 957 lights).

---

## 10. Shadows

The main sun casts shadows with **Cascaded Shadow Maps** (texel snapping — the shadow edges do not "shimmer" when the
camera moves). *Scene settings > Shadows* (`SceneSettings::Shadows`, `ShadowSettings`):

| Setting | Values | Default |
|---|---|---|
| Atlas size (`AtlasSize`) | 1024 / 2048 / 4096 | 4096 |
| Filter (`Filter`, `ShadowFilter`) | `Hard`, `PCF3x3`, `PCF5x5`, `Poisson` (16 points) | `PCF3x3` |
| Cascades (`CascadeCount`) | 1 ... 4 (a single cascade takes the whole atlas; an orthographic camera — one) | 3 |
| Split (`CascadeSplit`) | 0 even ... 1 logarithmic (more detail near the camera) | 0.75 |
| `DepthBias`, `NormalBias` | the balance between "acne" and a detached shadow | 0.0005, 1.0 |

The **Shadow distance** in the same section (shadows are drawn up to this distance from the camera; meters, 40 by
default) is not a field of `ShadowSettings` but of the scene settings themselves: `SceneSettings::ShadowDistance`
(`GetScene().GetSettings().ShadowDistance` in a script). The active quality level multiplies it by
`ShadowDistanceScale`.

Point and spot lights cast shadows when their **Casts shadows** is on, within a budget a frame - *Scene settings > Shadows*
also has **Local shadows** (`LocalLights`, 0 ... 16, default 8) and **Local shadow atlas** (`LocalAtlasSize`, 1024 / 2048 /
4096, default 2048); they use the same `Filter` and `NormalBias`. See [Local light shadows](#local-light-shadows).

A mesh whose Mesh Renderer has `CastShadows` off casts no shadow; `Cutout` materials give shadows with holes,
`Transparent` — no shadow. Shadows are culled separately by every cascade's volume and drawn with instancing. The active
quality level can limit these values ([section 15](#15-performance-and-quality-levels)).

---

## 11. Sky, HDRI, ambient light and fog

*Scene settings > Environment* and *Sky gradient and sun*:

- **Gradient sky** (when there is no HDRI): zenith / horizon / ground colors (`SkyTopColor`, `SkyHorizonColor`,
  `GroundColor`), the zenith curve (`Sky.Curve`), the fade to the ground (`Sky.GroundFade`), a **sun disc**
  (`Sky.SunDisc`, `SunSize` in degrees, `SunIntensity`, `SunGlow` — the halo) in the main sun's direction and color.
  The gradient is also used for ambient light and reflections. `DrawSky` off — the camera's `ClearColor`.
- **HDRI** (`EnvironmentMap`: an `.hdr` / `.png` / `.jpg` equirectangular panorama): diffuse light through SH9,
  reflections (specular) by mip level; `EnvironmentIntensity`, `EnvironmentRotation`. HDRI thumbnails in the content
  browser are tonemapped.
- **Ambient light** (`AmbientIntensity`) and **exposure** (`Exposure`; auto exposure — in post-processing).
- **Fog** (`FogEnabled`, `FogColor`, `FogDensity`, `FogHeightFalloff`) — by distance and height.

Sample: Showcase3D `Scenes/Sunset.zscene` (a sunset sky, bloom tint, lens dirt, chromatic aberration, film grain).

---

## 12. Post-processing

*Scene settings > Post-processing* (`SceneSettings::Post`, `PostProcessSettings`); new effects are off by default:

| Effect | Fields |
|---|---|
| Tonemapping | `Tonemap` (`TonemapMode`): `ACES` (default), `Reinhard`, `None` |
| Bloom | `Bloom`, `BloomThreshold`, `BloomKnee`, `BloomIntensity`, `BloomRadius`, `BloomTint` (the glow color), `BloomDirt` (lens dirt) |
| SSAO (3D) | `SSAO`, `SSAORadius`, `SSAOIntensity`, `SSAOBias` |
| Auto exposure (eye adaptation) | `AutoExposure`, `AutoExposureCompensation` (EV), `AutoExposureMinEV` / `MaxEV`, `AutoExposureSpeed` |
| Color | `Saturation`, `Contrast`, `Brightness`, `Tint` |
| Vignette, chromatic aberration | `Vignette`, `ChromaticAberration` |
| Film grain | `FilmGrain`, `FilmGrainSize` (strongest in the mid tones, after FXAA) |
| FXAA | `FXAA`, `FXAASubpixel` (after tonemapping and color) |

From a script during the game:

```cpp
auto& post = GetScene().GetSettings().Post;
post.Bloom = true;
post.BloomIntensity = 1.2f;
post.Vignette = 0.35f;            // for example when the hero is hurt
post.Saturation = 0.2f;           // almost black and white
```

**Render scale** (the *Rendering* section, `RenderScale`, 0.5 ... 2.0 — `Renderer::MinRenderScale` /
`MaxRenderScale`): the scene is drawn at this multiple of the view size and scaled with a linear filter — below 1 is
faster and softer, above 1 is supersampling. Both the editor viewport and the player. With **temporal AA** on, a scale
below 1 is upscaled by the TAA resolve instead ([temporal anti-aliasing and upscaling](#temporal-anti-aliasing-and-upscaling)).

---

## 13. The particle system

**Particle System** (`ParticleSystemComponent`, the simulation — `Scene/ParticleSystem.h`): fire, sparks, smoke, rain,
snow, magic, explosions, fireworks. The inspector is split into **modules** as in Unity — each with an enable checkbox,
an "enabled only" filter and **Add module**:

| Module | What |
|---|---|
| Main | cycle duration, looping, **prewarm**, start delay, simulation speed, space (world / local / another object), **when finished** (disable / destroy; the script's `OnParticlesFinished()`), **Play on start** (`PlayOnStart`) |
| Emission | N per second, a one-time burst at the start, a **burst table** (time, count, cycles, interval, probability) |
| Shape | point, circle, sphere, box, cone, line (2D), **mesh surface** (a primitive, a model or the object's Mesh Renderer) |
| Around the camera | weather: the emitter moves with the main camera, particles left behind wrap around to the front |
| Velocity (over lifetime), Speed limit | linear velocity with a curve, orbit, radial; damping |
| Color, Size (over lifetime) | a multi-point gradient; a curve (random between two curves / gradients) |
| Noise | a smooth 3D noise field (strength, frequency, octaves, seed — deterministic) |
| Collision | a ground plane or 2D / 3D physics colliders (raycasts, layers): bounce, damping, lifetime loss |
| Sub-emitters | at birth / death / collision / over the lifetime a child object's Particle System emits (fireworks, splashes) |
| Texture sheet | flipbook: columns x rows or sprite frames |
| Trail | a ribbon facing the camera |
| Rendering | billboards or stretched along the velocity; sorting (distance / age / none); additive or transparent |

3D billboards use **GPU instancing** — every system in one draw call (`ParticleRenderer`); flat 2D particles go into
the 2D batch with the sprites. In a viewport corner, Play / Pause / Restart / Stop and the particle count for the
selected system; the emitter shape with *Gizmos > Particle shape*.

**Presets**: 9 ready-made effects (the **Preset** menu in the inspector, *Object > Effects*, or `ParticlePresets`), and
**Save as preset** for your own — a `.zparticle` file (`Assets/Particles`), applied by dropping it from the content
browser onto the viewport / hierarchy / the Preset button.

From a script:

```cpp
EmitParticles(30);                                       // 30 from this object's system (nothing when inactive)
auto& ps = GetComponent<ParticleSystemComponent>();
ps.Play();  ps.Pause();  ps.Stop();  ps.Restart();       // Stop(false) - the existing particles stay
bool emitting = ps.IsEmitting();
GetScene().EmitParticles(other, 10);                     // another object's
void OnParticlesFinished() override { Destroy(); }       // a non-looping system has finished
```

Samples: Showcase3D `Scenes/Particles.zscene`, `ParticlesII` (meshes, noise, collision, trails, fireworks),
`ParticlesIII` (prewarm, burst tables, a galaxy of 9000 particles), `ParticlesIV` (presets, rain and snow).
Performance: `build/bin/ZaminBench` in its default mode (the `particle_bench` target) simulates ~50 000 particles
headless ([Benchmarks.md](Benchmarks.md#other-benchmarks)); the particle simulation is compiled with `-O2` even in
a Debug build (`ZAMIN_OPTIMIZE_PARTICLES_IN_DEBUG`).

---

## 14. From a script: color, effects, camera

| What | API |
|---|---|
| The 2D renderer's color (Sprite, otherwise Circle, Text, Tilemap) | `GetColor()`, `SetColor(c)`, `TweenColor(c, seconds, ease, onComplete)`, `FadeTo(alpha, seconds)` |
| Hit flash, outline | `Flash(color, seconds)`, `SetOutline(color, thickness)` |
| Tint animation | `PlayTint(color, duration, mode, cycles)`, `PlayTint()`, `StopTint()`, `IsTintPlaying()` ([Animation.md](Animation.md)) |
| Sprite frames | `SetSprite(name)`, `PlaySpriteSequence(prefix, fps, loop)`, `PlaySpriteClip(name)`, `GetSpriteSheet()` |
| Materials (3D) | `GetMaterial()`, `GetMaterial(submesh)`, `GetSharedMaterial()`, `SetSharedMaterial(path)`, `ResetMaterial()` |
| Particles | `EmitParticles(count)`, `ParticleSystemComponent::Play` / `Stop` |
| Camera | `ShakeCamera`, `StopCameraShake`, `SetCameraTarget` |

```cpp
// When an enemy is hit: a red flash, a camera shake, then a slow fade-out.
void OnMessage(const ScriptMessage& m) override
{
    if (m.Name != "Damage")
        return;
    Flash({ 1.0f, 0.3f, 0.25f, 1.0f }, 0.2f);
    ShakeCamera(0.25f);
    if ((m_Health -= m.Get<float>()) <= 0.0f)
        FadeTo(0.0f, 0.5f, Ease::OutQuad, [this] { Destroy(); });
}
```

---

## 15. Performance and quality levels

- **Frustum culling** — meshes the camera does not see are not drawn, by their world AABBs (a model's parts
  separately, skinned meshes by all their bones); in shadows every cascade by its own volume; in 2D sprites, circles,
  text, particle systems and tilemap chunks.
- **Material warm-up** — when a game starts (`Scene::OnRuntimeStart` calls `Renderer3D::RequestMaterialWarmUp`), the
  first frame with no asynchronous load or GPU upload pending draws every queued mesh once, with no frustum, occlusion
  or shadow receiver culling (after 600 frames of loading it draws anyway). The picture is the same; the frame costs
  more. A driver that compiles a shader variant the first time a program meets a set of bound textures (Mesa llvmpipe)
  compiles them all then, at the start, and not when the camera first turns towards a material.
  `Renderer3D::SetMaterialWarmUp(false)` or the environment variable `ZAMIN_MATERIAL_WARMUP=0` turns it off; the
  `OcclusionCity` render test checks that the warm-up frame culls nothing and draws the same picture.
- **GPU instancing** — the same mesh + the same material (every value the shader takes equal, not skinned, opaque /
  cutout) in one `glDrawElementsInstanced` call; in the shadow cascades too. For many identical objects use the shared
  asset, not material **instances** — instances break instancing.
- **Primitive LOD** — when a sphere, cylinder or cone is small on the screen (its radius below 6 % of half the view
  height) a copy with half the segments is drawn, below 1.5 % one with a quarter (`MeshLibrary::GetPrimitive(type,
  lod)`, `GetPrimitiveLOD`): at 1080p the outline changes by less than 0.3 pixels, and a distant sphere has 576 / 144
  triangles instead of 2 304. The shadow passes draw the same copy. In the Silk Road sample the frame's triangles went
  119K -> 53K.
- **Animation culling** — invisible models are not posed ([Animation.md](Animation.md#16-performance-caching-and-culling)).
- **2D batch order** (`BatchOrder`) — when sprites, circles and text alternate in the sorted 2D list, every switch used
  to flush a Renderer2D batch. Now draws that do **not overlap** on the screen move next to the previous one of their
  kind (the order of draws that cover each other does not change — the image stays identical to the bit); runs of
  sprites using more than 15 textures are grouped by texture. Statistics: `Flush2DTextures`, `Flush2DKind`,
  `Flush2DState` (why a batch was flushed early) and `Reordered2DCount`; for comparison
  `BatchOrder::SetEnabled(false)`. Measurement: [Benchmarks.md](Benchmarks.md#m25-optimization-before-and-after).
- **World transform cache** — the result of `Scene::GetWorldTransform` is kept and recomputed only when the object's
  Translation / Rotation / Scale, its parent or the parent's world transform changes (it notices a script writing to
  `Transform()` directly too); drawing and physics read from this cache every frame.
- **Background loading** (`AsyncLoader`) — when a scene opens in the editor, textures and models are read on worker
  threads and uploaded to the GPU on the main thread at ~4 ms per frame; meanwhile a texture shows a transparent
  placeholder and a model is not drawn (`TextureLibrary::LoadAsync`, `Model::LoadAsync`, `IsReady()` /
  `IsLoading()`). Automatic screenshots (`ZAMIN_SCREENSHOT`, `ZAMIN_MAX_FRAMES`) and the player usually load at once;
  `ZAMIN_ASYNC_LOAD=0 / 1` forces it.
- **Shader cache** (`ShaderCache`, program binaries) — linked shader programs are written to
  `~/.cache/zamin/ShaderBinaries` and on the next run are handed back to the driver instead of being compiled
  (`GL_ARB_get_program_binary`, available in OpenGL 4.1). The key is the program's name, both source texts and the
  driver (vendor, renderer, version): when a shader changes or the driver is updated the old file is not read; a file
  the driver refuses is deleted and the program is compiled from source; when the driver offers no binary format
  (`GL_NUM_PROGRAM_BINARY_FORMATS` = 0) it compiles every time. A "Shader cache" row in the Statistics window,
  `Shaders: N from cache ...` in the log; `ZAMIN_SHADER_CACHE=0` — off.
- **Frame uniform buffer** — the mesh shaders' per-frame values (camera, cascades, the sun and other lights, fog, sky,
  IBL) are in one std140 uniform block (`ZaminFrame`, `UniformBuffer`): `EndScene` uploads it once and all three mesh
  programs (plain, skinned, instanced) read from it — before, there were ~50 `glUniform` calls per program. OpenGL 4.1
  has no `layout(binding)`, so the block is bound with `Shader::BindUniformBlock` (`glUniformBlockBinding`).
- **Culling in the shadow pass** — besides the casters outside a cascade's volume, casters inside the cascade whose
  shadow **cannot fall** where the camera sees at that cascade's depth are not drawn either (objects behind the camera
  or at the edge of the view): the caster's box is extended along the light direction and compared with the camera's
  volume in that cascade's range (with a margin for the filter and the normal offset) — the image does not change.
  Statistics: drawn / culled per cascade and the "invisible shadow" count (`CascadeShadowCasters`,
  `CulledShadowByViewCount`); `Renderer3D::SetShadowReceiverCulling(false)` — for comparison.
- **World HLOD proxies** (`WorldHLODBatch`, [Terrain.md](Terrain.md#hlod-proxies-for-unloaded-cells)) — a streamed
  world's baked cell proxies, all in one set of paged vertex / index buffers with one 1024 x 1024 palette atlas (an
  8 x 8 tile per proxy). `Renderer3D::SubmitWorldHLOD` tests each visible proxy against the camera frustum and draws
  them in the opaque pass with the lit mesh shader: one `glMultiDrawElements` per page and crossfade step (the foliage
  HLOD's 16-step dither), with no shadow. The batch's model matrix follows the floating origin. The counts are
  `WorldHLODProxies`, `WorldHLODTriangles` and `WorldHLODDraws`; the foliage LOD debug view draws the proxies flat blue.
- **Packed foliage culling, LOD and HLOD** (`FoliageComponent`, `FoliageBatch`) — up to 65 536 static instances per
  component culled per instance (frustum + distance) with a per-instance near/far LOD: on OpenGL 4.3 by a compute shader
  that writes compacted instance buffers and the indirect draw commands (`glDrawElementsIndirect`), on GL 4.1 (or the
  inspector's CPU choice) by the same rules on the CPU. The same pass builds the shadow set (instances inside a shadow
  cascade's volume), which the cascades draw instead of every instance. Far cells (`HLODDistance`, `HLODCellSize`)
  collapse into a baked, cached clump proxy each, crossfaded with a 16-step screen-door dither over `HLODFade` metres
  (`u_LODFade` / the per-instance fade attribute in the mesh shader). Statistics: `FoliageNear`, `FoliageFar`,
  `FoliageShadowInstances`, `FoliageHLODCells`, `FoliageHLODInstances`, `FoliageCullCPUMilliseconds`,
  `FoliageCullGPUMilliseconds` (timestamp queries); `Renderer3D::SetFoliageLODDebugView(true)` colours the LODs and
  proxies. Details: [Terrain.md](Terrain.md#packed-foliage-and-two-model-lod); measurement (~1M instances, llvmpipe):
  [Benchmarks.md](Benchmarks.md#dense-packed-foliage-zaminbench---foliage).
- **Texture residency** (`TextureStreaming`, [below](#texture-residency)) — textures stream their mip levels by
  their size on the screen within the quality level's texture budget; small mips first, the least-needed dropped.
- **Clustered lights and occlusion culling** ([below](#clustered-lights-and-occlusion-culling)) — point and spot lights
  sorted into 16 x 9 x 24 view clusters (each pixel adds only its cluster's), and in large scenes (48 or more meshes in
  the frustum) a two-phase, conservative depth-pyramid test that leaves out meshes, HLOD proxies and foliage HLOD cells
  no pixel can show. Statistics: `LocalLights`, `ClusteredLights`, `LightClusterMax`, `LightClusterOverflow`,
  `OcclusionCandidates`, `OcclusionOccluders`, `OcclusionTested`, `OcclusionCulled`, `OcclusionCulledProxies`,
  `OcclusionMilliseconds`; `Renderer3D::SetOcclusionCulling(false)` (`ZAMIN_EDITOR_OCCLUSION=0`) to compare.
- **Render scale** — on a slow GPU even 0.75 gives a noticeable speed-up.
- **Quality levels** (*Project settings > Quality*, `Quality`): limit the shadows, SSAO, bloom, FXAA, auto exposure,
  render scale and texture size a scene asks for (Low / Medium / High / Ultra or your own). From an in-game menu:
  `Quality::SetLevel(n)`, `Quality::SaveSettings()`; player: `--quality <name>`
  ([ProjectSettings.md](ProjectSettings.md#5-quality-levels)).

Turning them off for comparison: `ZAMIN_EDITOR_NO_CULLING=1`, `ZAMIN_EDITOR_NO_INSTANCING=1` (in the player
`ZAMIN_PLAYER_NO_CULLING`, `ZAMIN_PLAYER_NO_INSTANCING`); in code `Renderer3D::SetFrustumCulling(false)`,
`Renderer3D::SetInstancing(false)`.

---

## 16. In the editor: view modes, gizmos, statistics

- **View modes** (the viewport toolbar, `RenderDebugView`): normal, lighting only, normals, albedo, roughness, metallic
  (the value views without tonemapping); **wireframe** — edges only or surface + edges (`WireframeMode`). Automation:
  `ZAMIN_EDITOR_VIEW_MODE=lighting|normals|albedo|roughness|metallic`, `ZAMIN_EDITOR_WIREFRAME=1|shaded`,
  `ZAMIN_EDITOR_RENDER_SCALE=<0.5..2>`.
- **Gizmos** (*View > Gizmos*): the camera frustum, light directions, bounds (bounding box — local / world AABB),
  skeletons, normals, the particle shape; the **selection outline** (shader based, around meshes / sprites / text /
  tilemaps).
- **Statistics** (*Window > Statistics* and the statistics overlay in the viewport): FPS, frame time, draw calls,
  triangles, drawn / culled / instanced meshes, shadow draws, packed foliage (instances per LOD, the shadow set, HLOD
  cells, the culling's CPU / GPU time), 2D objects, tile chunks, particles (`Renderer::GetStats()` — `RenderStatistics`). `ZAMIN_EDITOR_STATS=1` / `ZAMIN_PLAYER_STATS=1` log the last frame's
  statistics on exit.
- **Profiler** (*Window > Profiler*): the CPU sections `Render`, `3D`, `2D and UI`, post-processing, and the
  asynchronous GPU timeline time. The GPU row shows the last value, the average/min/max of 120 results, and the pending
  and skipped measurements. Eight timestamp pairs are used; a result that is not ready is not waited for, and when the
  pool is full the measurement is skipped. The result arrives a few frames late, and swap/vsync and the FPS limiter are
  outside the markers. The GPU timeline can also include idle time inside the CPU submission interval; it is not a GPU
  busy percentage. A Mesa llvmpipe result is not used as an estimate for a physical GPU.
  C++ API: `Zamin/Renderer/GPUProfiler.h`; `GetStats()` and `SetEnabled()` on the main GL thread; the Application
  handles Begin/End/Shutdown itself. `ZaminGPUProfilerTests` checks the timer, the toggle and the bounded queue in a
  real GL 4.1 context.

More about the editor: [Editor.md](Editor.md#5-viewport).

---

## 17. Sample scenes

| Project / scene | What it shows |
|---|---|
| Showcase3D `Scenes/Showcase.zscene` | PBR, shadows, bloom, a physics tower (material instances) |
| Showcase3D `Scenes/MaterialGallery.zscene` | surface types, transparency order, a row of standard materials |
| Showcase3D `Scenes/Lights.zscene` | 29 point and spot lights |
| Showcase3D `Scenes/Sunset.zscene` | 3 suns, a gradient sky and sun disc, post-processing effects |
| Showcase3D `Scenes/Particles.zscene` ... `ParticlesIV.zscene` | every module of the particle system and the presets |
| Showcase3D `Scenes/DebugDraw.zscene` | `DebugDraw` shapes |
| Platformer2D `Scenes/Showcase2D.zscene` | parallax, Camera 2D Follow |
| Platformer2D `Scenes/TopDown2D.zscene` | 2D lighting, sort by Y, the pixel-perfect camera, a 9-slice HUD, tint animations |
| Platformer2D `Scenes/Tilemap2D.zscene` | tilemap layers, auto-tile, animated tiles |
| Adventure3D `Scenes/Island.zscene` | a complete 3D scene: a skinned robot, a spot lantern, fog, particles |
| Brookside2D `Scenes/Brookside.zscene` | authored pixel art: a grid-atlas tileset, a packed props atlas, a sprite walk clip, PBR water / flagstones under the tilemap ([below](#authored-content-and-the-content-roundtrip)) |
| Brookside3D `Scenes/Clearing.zscene` | authored 3D content: a heightmap terrain with PBR layers, glTF / OBJ models with PBR materials, grass and bush foliage, atlas sprites |

---

## 18. Common problems

| Symptom | Cause and fix |
|---|---|
| A black screen in the game / nothing is drawn | No main camera, the camera object is inactive, or the camera looks the wrong way; in 2D an orthographic camera and the objects' Z inside near / far |
| A white / pink rectangle instead of the image, `Texture failed to load: '...' - ...` in the console | Wrong path or a broken file; the red mark in the content browser and the reason in the asset inspector, **Retry** |
| Pixel art is blurry | Filter — pixel in the image import settings, Sprite Renderer `PixelArt`, pixel-perfect on an orthographic camera |
| Transparent objects in the wrong order | `Transparent` surfaces are sorted by their center — give large / intersecting surfaces a `SetSortPriority` (material priority); *View > Transparency order* |
| Shadow "acne" or a shadow detached from the object | Tune `DepthBias` / `NormalBias`; reduce the shadow distance or add cascades |
| Emission does not glow | Bloom is off or `EmissionStrength` x color is below 1 (the bloom threshold `BloomThreshold`) |
| The 33rd light does not light anything | More than 32 local lights — the ones affecting the camera most are chosen; make the unneeded ones inactive |
| Many identical objects are slow | Material instances (`GetMaterial()`) turn instancing off — use a shared material or fewer instances |
| A Lit sprite is dark | No 2D light in the scene and low 2D ambient light — *Scene settings > 2D lighting* |

---

## 19. Tests and benchmarks

- **Rendering regression test** (`ZaminRenderTests`, `Tests/render_tests.sh`): reference scenes are drawn offscreen
  through a view's render graph (`ViewFrame`) and compared with `Tests/Reference/*.png` (`TAAConvergence`, `TAAUpscale`,
  `TAAGhosting` also measure the temporal AA against a 2x2 supersampled picture and a moving cube's trail) — [Testing.md](Testing.md#2-rendering-regression-test---zaminrendertests).
- **Render benchmark**: `ZaminBench --render` (10 000 sprites, 1 000 meshes; `Tests/render_bench.sh`) — [Benchmarks.md](Benchmarks.md).
- **Content roundtrip** (`Tests/content_roundtrip_test.py`, ctest `ContentRoundtrip`): the authored Brookside samples
  imported, edited with undo, saved, cooked three times and exported; the exported frame against
  `Tests/Reference/ContentRoundtrip/` with the same thresholds — [below](#authored-content-and-the-content-roundtrip).
- **Dense foliage benchmark**: `ZaminBench --foliage` (~1M packed instances, CPU against GPU culling, with and without
  HLOD; `Tests/foliage_bench.sh`, smoke `ctest -R BenchFoliageSmoke`); the GL oracle `ctest -R FoliageGPUCulling`.
- **Unit tests** (the part without a GPU: sorting, culling math, materials JSON, particle simulation, shadow
  settings ...):

```bash
./build/bin/ZaminTests "*Material*:*Particle*:*Sorting*:*Shadow*:*Frustum*:*Instanc*:*Light*:*Sprite*:*Tilemap*"
./build/bin/ZaminTests "RenderGraph*:TemporalAA*"     # graph compiling (order, culling, aliasing, cycles), TAA's CPU side
./build/bin/ZaminTests "LightClusters*:OcclusionPyramid*" # the cluster grid and the depth pyramid against brute-force oracles
```

- **Large scenes**: the render cases `ManyLights` (256 lights; the same picture as one cluster listing every light) and
  `OcclusionCity` (a fast fly-through of the stress city: every frame the same picture as without occlusion culling);
  `ZaminBench --large-scene` (`Tests/large_scene_bench.sh`, smoke `ctest -R BenchLargeSceneSmoke`); the editor test
  `Tests/large_scene_editor_test.py` - [below](#clustered-lights-and-occlusion-culling).
- **Local light shadows**: `./build/bin/ZaminTests "LocalShadow*:LightShadow*"`, the render cases `SpotShadow`,
  `PointShadow`, `ManyShadowedLights`, `Tests/local_shadows_editor_test.py` - [below](#local-light-shadows).

---

## 20. Short API reference

| What | API |
|---|---|
| Camera | `CameraComponent` (`Camera`, `Primary`, `ClearColor`, `Shake`, `PixelPerfect`), `SceneCamera::SetProjectionType`, `SetOrthographicSize`, `SetPerspectiveVerticalFOV`, `Camera2DFollowComponent`, `ShakeCamera`, `SetCameraTarget` |
| 2D | `SpriteRendererComponent`, `CircleRendererComponent`, `TextComponent`, `TilemapComponent`, `ParallaxComponent`, `Light2DComponent`, `PixelPerfectSettings`, `TintAnimationComponent` |
| 3D | `MeshRendererComponent`, `DirectionalLightComponent`, `PointLightComponent`, `SpotLightComponent`, `Scene::CollectLights` |
| Materials | `MaterialAsset` (`SetColor`, `SetOpacity`, `SetEmission`, `SetMetallic`, `SetRoughness`, `SetTiling`, `SetOffset`, `SetAlbedoMap`, `SetSortPriority`), `MaterialShader`, `MaterialBlendMode`, `MaterialPresets::GetAll`; scripts: `GetMaterial`, `GetSharedMaterial`, `SetSharedMaterial`, `ResetMaterial` |
| Scene settings | `SceneSettings` (`DrawSky`, `Sky`, `EnvironmentMap`, `AmbientIntensity`, `Exposure`, `Shadows`, `ShadowDistance`, `FogEnabled`, `RenderScale`, `Post`, `Lighting2D`) |
| Post-processing | `PostProcessSettings`, `TonemapMode`; `PostProcessor::Apply` |
| Shadows | `ShadowSettings` (`AtlasSize`, `Filter`, `CascadeCount`, `CascadeSplit`, `DepthBias`, `NormalBias`), `ShadowFilter` |
| Particles | `ParticleSystemComponent` (`Play`, `Pause`, `Stop`, `Restart`, `IsEmitting`), `EmitParticles`, `Scene::EmitParticles`, `ParticlePresets`, `OnParticlesFinished` |
| Low level | `Renderer2D::BeginScene` / `DrawQuad` / `DrawCircle` / `DrawLine` / `DrawString` / `EndScene`, `Renderer3D::SubmitMesh`, `SetFrustumCulling`, `SetInstancing`, `Renderer::GetStats` (`RenderStatistics`) |
| Quality | `Quality::SetLevel`, `GetLevel`, `GetLevelCount`, `GetLevelName`, `SaveSettings` |
| Texture residency | `TextureStreaming` (`SetBudget`, `SetSettings`, `Update`, `Flush`, `GetStats`, `Inspect`, `SetDebugView`, `NoteTexelRatio`, `FitBudget`), `TextureBytes`, `Texture2D::GetResidentMip` / `GetResidentBytes`, `TextureImportSettings` (`MaxSize`, `Compression`, `Streaming`) |


## Visibility of large 2D tilemaps

`GetVisibleTilemapChunks` checks small maps directly. With more than 64 chunks the bounds of large areas are checked
hierarchically: a part that is completely invisible is dropped in one check, and a part that is completely visible is
taken without separate leaf tests. The final chunks are drawn in the same row-major order as before. Without a frustum
every chunk is taken. Rotation, a negative tile size and a perspective camera are supported.
`GetVisibleTilemapChunksWithStats` also returns a bounds-test counter. This is a CPU visibility improvement; it does
not mean asset streaming or a static tile GPU cache was added.

## Texture residency

Texture residency keeps the textures read from files within a **texture memory budget** by streaming their mip levels:
small mips load first, finer ones stream in when a texture's size on the screen asks for them, and under the budget the
mips of the least-needed textures are dropped again. It works the same in 2D (sprites, atlas frames, tilemap tiles, UI
quads) and 3D (mesh materials, terrain layers). Code: `Renderer/TextureStreaming.h` (the policy, platform neutral),
`Platform/OpenGL/OpenGLTexture.cpp` (the GPU side), `Asset/TextureMipSource.h` (reading levels),
`Asset/TextureCompress.h` / `Asset/TextureCook.h` (BC blocks and ZTEX 2 mip chains).

![The Texture Residency panel over the TextureResidency3D sample](images/texture-residency-panel.jpg)

**The budget.** Each quality level has its own *Texture budget (MiB)* (Project settings > Quality, `.zproject`
`"Quality"` → `"Levels"` → `"TextureBudgetMiB"`; the panel below edits the active level's). `0` - the default - means no
budget: textures load whole as they always did (and are still listed and counted). With a budget, `Quality::SetLevel`
gives it to `TextureStreaming::SetBudget`, and from then on:

- **Minimum mips first.** A texture with mipmaps, linear filtering and *Streaming* on (its import settings) is loaded
  from its **minimum mip**: the levels no larger than 64 px (`Settings::MinResidentSize`) - a 2048 px texture starts as
  a 64 px level and its chain (21 KB as RGB8, 2.7 KB as BC1). Its logical size (`GetWidth` / `GetHeight`, UVs, sprite
  pixels) is always the source's. The minimum mip is never dropped: a texture whose levels are not there yet draws
  softer, never as a hole. `TextureStreaming::GetStats().Holes` counts the draws of a texture with no level at all (an
  asynchronous first load's placeholder); the samples and tests require 0.
- **Wanted mip from the screen size.** Renderers report how many texels of a texture fall on one screen pixel
  (`NoteTexelRatio`); the wanted level is `floor(log2(ratio))` (+ `MipBias`), never finer than the levels the quality
  level skips. Sprites, atlas frames and tilemap tiles: their quad's projected edges against the frame's share of the
  texture (`NoteQuad`, in `Renderer2D::DrawQuad*` - orthographic and perspective cameras). Meshes: the mesh's **UV
  density** (texture coordinate units per local unit, area-weighted over its triangles: `Mesh::GetUVDensity`), the
  material tiling and the object's scale, at the nearest point of its bounds (`Renderer3D::EndScene`, after frustum
  culling). Terrain layers: their metre tiling (`TerrainLayer::Tiling`). A texture bound without a size (particles,
  foliage, an HLOD proxy, a custom shader) wants its finest level; one not drawn at all, its minimum.
- **Hysteresis and priorities.** More detail is wanted at once; less only after it was wanted for `DropDelayFrames`
  (60) frames in a row. A texture's priority is its share of the screen, aged by the frames since it was last drawn.
- **Fitting the budget** (`TextureStreaming::FitBudget`, pure and unit-tested): every texture's target starts at what it
  wants, keeping finer levels it already has while there is room (a cache). Over the budget, one level at a time comes
  off the **least-needed** texture: first detail nothing wants any more (seen longest ago first), then the lowest
  priority - never past a texture's minimum mip, never a texture whose streaming is off. The room the last drops left is
  then given back, most needed first. Room for the next stream-in's swap is kept (its old object lives until the new one
  is complete).
- **Transitions, never a stall.** A texture moves between levels by building a **new GPU object** with the target's
  chain and swapping it in when complete (what holds the texture asks for its object every draw; a pending object is
  never shown). The levels the old object already has are copied on the GPU (`glCopyImageSubData`, GL 4.3 /
  `ARB_copy_image`; without it they are read again); only the missing ones are **read on a job system worker**
  (`TextureMipSource`: a cooked chain's levels directly, a source image decoded and halved). The main thread uploads
  them in rows (block rows for BC) within `UploadBytesPerFrame` (4 MiB) a frame, at most `MaxTransitions` (4) at once.
  A drop needs no read and is done in one step. Every Update's resident + transient bytes stay within the budget: a
  stream-in starts only when its new object fits next to everything resident and the objects of the transitions under
  way. **Synchronous** mode (`TextureStreaming::SetSynchronous`; the default for automated captures - `ZAMIN_SCREENSHOT`,
  `ZAMIN_MAX_FRAMES` - unless `ZAMIN_ASYNC_LOAD=1`) finishes every transition in the Update that starts it, for
  frame-exact pictures.
- **Exact bytes.** `TextureBytes::Level / Chain` give a level's bytes in its format (block formats rounded up to whole
  4x4 blocks); every GPU object's `TrackedMemory` (the Statistics panel's texture memory) and the streamer's totals use
  them, transitions' new objects included. These are the bytes requested from the driver (an RGB8 texture counts 3
  bytes a texel; a driver may pad it), not physical VRAM.

**Formats.** In the editor textures are their sources: R8 / RGB8 / RGBA8. An export cooks them to ZTEX 2 mip chains,
by default **BC1 / BC3 / BC4** blocks - a 2048 px texture's chain is 2.7 MB instead of 16.8 MB as RGB8
([BuildAndExport.md](BuildAndExport.md#texture-cook)); a single-channel BC4 texture samples like R8 (white with the
value as alpha), BC5 keeps red and green - a BC5 normal map has its Z rebuilt by the shader (`UnpackNormal` in
`Renderer3D.cpp`: z = sqrt(1 - x^2 - y^2) when the sampled blue is 0; meshes and terrain layers alike).

**Per-texture import settings** (the asset inspector's texture section, the Texture Residency panel; `.zmeta`):
*Max size* (`"MaxSize"`: the largest level ever resident or cooked; the logical size stays), *Compression* (`Auto`,
`None`, `BC1`, `BC3`, `BC4`, `BC5`: what the cook stores), *Streaming* (`"Streaming": false` - always whole, e.g. a
texture read back by code), *sRGB*, *Mipmaps*, filtering. Applying them reimports the texture in place. Applied in the
panel, a change is a step of the panel's **texture import history**: *Undo* / *Redo* in the panel, Ctrl+Z / Ctrl+Y while
the panel has focus (the scene's own undo is not touched) write the settings back and reimport. Applied in the asset
inspector, it is a step of the editor's Undo history like a material's Save ([Editor.md](Editor.md#11-undo-autosave-and-recovery)).

**The Texture Residency panel** (*Window > Texture Residency*): the active quality level and its budget (editable), a
budget bar (resident + transient against the budget: green, yellow above 90 %, red over), the wanted / peak / whole
bytes, transitions, uploads and the update's time; a table of every texture - size, format, **resident**, **wanted** and
target mip (with the level's size), exact bytes, state (`ok`, `streaming`, `budget` - coarser than wanted because of
the budget, `minimum`, `pinned`, `failed`) - with a name filter, a filter by state and sorting; the selected texture's
import settings with Apply / Revert / Reimport / Undo / Redo.

**The mip debug view** (the panel's checkbox, or the viewport's view mode menu > *Textures*; `TextureStreaming::
SetDebugView`): streamed textures draw as one colour each - green at the wanted level, blue finer (kept while there is
room), yellow one level coarser, red two or more coarser (the budget, or still streaming in), grey not streamed.

![The mip debug view: the paintings near the camera at their wanted level, the farther ones coarser](images/texture-mip-debug-view.jpg)

**Statistics.** `TextureStreaming::GetStats()` / `Inspect()`; `ZAMIN_TEXTURE_STATS=<N>` logs one line of key=value
numbers every N frames and at exit (`Texture residency: frame=... resident=... transient=... budget=... peak=...
wanted=... whole=... in=... dropped=... over=... holes=... update_ms=...`), which the tests read.

**Samples.** `Projects/TextureResidency2D` - 16 sprites of 2048 px and a 2048 px tileset (285 MB with their mips as
RGB8) on a board a Visual Script graph pans and zooms (scale 0.4 - 6), budgets 24 / 32 / 48 / 96 MiB (Low ... Ultra).
`Projects/TextureResidency3D` - a gallery hall of 12 paintings, the floor and a terrain with two layers, 15 textures of
2048 px (252 MB), a camera graph flying down the hall and back, budgets 32 / 48 / 64 / 128 MiB. Both are generated by
`Tools/samples/gen_texture_residency.py`; their logic is Visual Script only.

**Tests and numbers.** Unit tests (`Texture*`, `ImportSettingsHistory*`, `QualityLevelTextureBudget`): exact sizes, BC
round trips (BC1 36.5 dB, BC3 37.7, BC4 / BC5 51 on a smooth picture), ZTEX 2 partial reads and damage, mip sources, the
budget fit, hysteresis, screen-size math, the streamer's frames against a fake GPU side, import keys and their history,
quality budgets, the cook's formats and cache. `ZaminTextureStreamingTests` (ctest `TextureStreamingGPU`, a real GL
context): minimum mips first with exact bytes and pixels, streaming in over frames from workers only, drops by GPU copies
under the budget, no hole, a BC1 chain uploaded as blocks, a reload at the level it had, every allocation returned.
`Tests/texture_residency_test.py` (ctest `TextureResidency`): both samples in the Player at their High and Low levels and
the 3D sample exported - within the budget on every logged frame, mips streamed in and dropped, no hole, no update over
100 ms (Debug, llvmpipe: 6 - 24 ms at most, a 4 MiB upload). `Tests/texture_editor_test.py`: the panel, the debug view,
import settings with Undo / Ctrl+Z / Redo and a budget cut in the real editor. `ZaminBench --textures`
([Benchmarks.md](Benchmarks.md#texture-residency-zaminbench---textures)).

**Limits.** Measured on Mesa llvmpipe only, not a physical GPU. No sparse / virtual textures: a transition re-creates the
texture's object (the finest level of a 2048 px RGB8 texture is a 16 MB object while it streams in). The editor streams
uncompressed sources (a stream-in decodes the PNG again on a worker); only exports carry BC chains. No BC7 / ETC2 /
ASTC. Textures of world streaming's stager (`TextureLibrary::Stage`), of models' embedded images and of version 1 cooked
files load whole and are pinned (counted, never dropped). One budget for every texture; no separate budgets per
category. The size feedback uses each object's nearest point and its larger texture axis (conservative: anisotropic
surfaces keep a finer level than they need).

## Authored content and the content roundtrip

Two samples are made of authored asset files only - pictures drawn pixel by pixel or painted, models built by hand -
each imported through the editor's normal import path with its import settings (`.zmeta`); nothing is generated when
they load:

![Brookside2D: hand-drawn tiles from a grid atlas, props from a packed atlas, PBR water and flagstones under the tilemap](images/brookside2d.png)

- **`Projects/Brookside2D`** - 18 tiles of 16 px (`Sprites/Tiles/`) built by the editor into a **grid atlas**
  (`Tiles.zatlas`, 6 columns: the tilemap's tileset), 11 props (`Sprites/Props/`) packed into `Props.zatlas`, the
  hero's four named walk frames and `Animations/hero_walk.zsanim`, **PBR** water and flagstone maps of 64 px (albedo,
  normal, metal-roughness, nearest filtering) on two planes under holes in the 28 x 16 tilemap, lit by the sun and two
  point lights, a brook sound and a Visual Script walk. The orthographic camera shows 15 tiles: 3 screen pixels per art
  pixel at 720 p.
- **`Projects/Brookside3D`** - a 65 x 65 terrain imported from a 16-bit heightmap (`Terrain/clearing-height.png`, the
  terrain panel's *Heightmap import*), grass / dirt / rock layers of 128 px (albedo, normal, ORM), hand-built glTF
  models (`Well.gltf` with stone / water / wood parts, `Crate.gltf`, `Lamp.gltf`) and OBJ meshes (boulders, bushes) with
  six PBR `.zmat` materials (the crate's metal-roughness map makes its iron corners metallic), 900 grass tufts and 36
  bushes as packed foliage with far LODs, ten flower sprites from `Flowers.zatlas`, a wind sound and a Visual Script
  orbit camera.

![Brookside3D: the clearing in the exported game](images/brookside3d.jpg)

**The content roundtrip** (`Tests/content_roundtrip_test.py`, ctest `ContentRoundtrip`; [Testing.md](Testing.md#content-roundtrip))
takes both through the real editor: the atlas pages rebuilt byte-identical from their sources, every asset imported,
texture / model / sound import settings and a material edited in the asset inspector and an entity moved - each an Undo
step, undo and redo giving byte-identical files - the scene saved, three exports whose cooks are identical, the exported
game's frame compared with `Tests/Reference/ContentRoundtrip/` and, after undoing everything and saving again, every
project file identical to the committed sample. `Tests/content_editor_test.py` does the material part with real input:

![A material saved in the inspector, then undone with Ctrl+Z: the file is the original again, the inspector shows its values](images/content-material-undo.jpg)

**Limits.** llvmpipe only (no physical GPU measured). The art is small (16 px tiles, 64 / 128 px PBR maps): it shows the
pipeline, not a production art budget. The terrain's paint weights are part of the scene (there is no splat-map import);
only its heights come from the heightmap. 2D sprites have no normal maps (the PBR surfaces in the 2D sample are 3D
planes under the tilemap). The roundtrip edits one material and a few import settings, not every field.

## The render graph

Every view's frame - the player's screen, the editor viewport, each extra scene view, the render tests and the render
benchmark - runs as a **render graph** (`RenderGraph`, `Zamin/Renderer/RenderGraph.h`): passes that declare the targets
they read and write, compiled, then executed. `ViewFrame` (`Zamin/Renderer/ViewFrame.h`) builds a view's graph:

```cpp
ViewFrame frame("Player");                       // one per view: the graph, temporal AA's and auto exposure's history
ViewFrame::Desc desc;
desc.SceneTarget = sceneTarget;                  // HDR colour (+ entity IDs) + depth, render size
desc.TemporalAA = scene->GetSettings().Post.TemporalAA;
desc.OutputSize = { width, height };
frame.BeginRecording(desc);                      // a "Clear" pass first; scenes record from here on
scene->OnUpdateRuntime(ts);                      // the scene's passes are recorded, nothing is drawn yet
frame.EndRecording();
ViewFrame::PostDesc post;
post.Projection = scene->GetLastProjection();
post.OutputWidth = width;
post.OutputHeight = height;
frame.AddPostProcessing(post, scene->GetSettings().Post, frame.GetGraph().ImportBoundTarget("Screen", width, height));
frame.Execute();
```

- **The passes of a frame**, in the order they run: `Clear`, then per 3D scene `Light clusters` and the compute pass
  `Light cluster build`, the compute pass `Foliage culling` (packed foliage), `Shadows` (into the imported shadow atlas),
  `Opaque` (opaque and cutout surfaces), `Velocity` (motion vectors of moved meshes, transparent ones included), `Sky`,
  `Editor grid`, `Transparent`, then `2D and UI` (sprites, text, tilemaps, particles, the screen UI) and `Velocity (2D)`
  (the motion vectors of moving sprites and particles); `TAA resolve`; post-processing (`SSAO`, `SSAO blur`,
  `Bloom downsample` / `Bloom upsample` per level, the `Luminance` chain and `Exposure adaptation`, `Tonemap`, `FXAA`); the
  view's own passes (the editor's `Scene statistics`, `Picking readback`, `Editor overlays`; the player's `Overlays`: the
  deferred UI, debug drawing, the scene fade). An additive scene adds its own set (`Opaque (more scenes)` ...).
- **Recording.** While `ViewFrame` records (`FrameRecording::GetActive()`), `Renderer3D::EndScene` does its CPU work at once
  (culling, surface states, the transparent order, the selection's silhouettes) and moves the scene into a packet its passes
  draw later; `Scene::RenderScene` adds its 2D part as a pass. Outside a recording (thumbnails, material previews, scripts
  that draw a picture of their own) everything draws at once, as before.
- **Compiling** (`RenderGraph::Compile`): a read waits for the last pass declared before it that writes the target (or the
  first one declared after it), a write for the earlier writers and readers, `RenderGraphBuilder::After` adds an explicit
  edge; the passes run in a topological order (declaration order among equals) and a **cycle is rejected** (the error names
  the passes). A pass is **culled** when nothing needs what it writes: it has no side effect (`SideEffect`), writes no
  imported target and no running pass reads it - the motion vectors, for example, are declared in every frame but only the
  TAA resolve reads them, so without temporal AA the `Velocity` pass never runs and its target is never made.
- **Transient targets** (`CreateTarget`, a `RenderGraphTargetDesc`: size and attachment formats) live from the first to
  the last running pass that touches them and come from a shared pool (`RenderTargetPool`); two targets with the same
  description whose lifetimes do not overlap share one framebuffer (**aliasing**). Imported targets (`Import`,
  `ImportTexture`, `ImportBoundTarget`) are the view's own (the scene target, the output, the histories, the shadow atlas).
  In today's frames the post chain's lifetimes overlap (the composite reads them all), so aliasing saves little there; the
  pool makes the next view's graph reuse the previous one's framebuffers.
- **Timing**: every pass runs between two GPU timestamp queries (never waited for; a few frames late) and its CPU time is
  measured; both are averaged per pass name (`RenderGraph::GetTiming`). The *Measure GPU time* switch of the Profiler turns
  the queries off too.
- **Checks**: a pass that binds or samples a target it did not declare is reported in the log (once a frame).
- A pass's work is stored inline (`RenderGraphExecuteFunction`, captures up to 192 bytes) and larger data in the graph's own
  memory (`AllocateData`): a view's graph is reset every frame and allocates nothing once warm.

`PostProcessor::Apply` (one picture: thumbnails, previews) builds a graph of its own with the same passes
(`PostProcessor::AddPasses`).

### Compute passes

A graph has **compute passes** too (`RenderGraph::AddComputePass`, `RenderGraphPassKind::Compute`): passes that dispatch
compute shaders (OpenGL 4.3) reading and writing buffers and images. They are declared, ordered, culled and timed like
the others (a GPU timer each), and every pass says *how* it touches a resource (`RenderGraphBuilder::Read` / `Write` /
`ReadWrite` with a `RenderGraphUsage`: `Attachment`, `Texture`, `Storage`, `Image`, `Uniform`, `Indirect`, `Vertex`,
`Index`, `Transfer`; without one, the pass kind's default). What a shader stores through `Storage` or `Image` is not
ordered with the rest of the pipeline, so `Compile` puts **one memory barrier** right after the storing pass
(`glMemoryBarrier`) with the bits of every later use of what it stored (`Texture` -> texture fetch, `Indirect` ->
command, `Vertex` -> vertex attrib, `Transfer` -> buffer update / pixel buffer ...) until the next storing write; what is
still pending at the end of the frame gets buffer update (and storage, for an imported resource read by the next frame).
`RenderGraph::GetBarriers` gives a pass's barrier, `GetRenderGraphBarrierNames` names it. Below GL 4.3 the cluster build
and the occlusion passes are not declared (their CPU paths run), `Foliage culling` runs its CPU loop and no barrier is
issued (no `glMemoryBarrier`).

The compute passes of today's frames:

- **`Light cluster build`** (per 3D scene, GL 4.3, on by default): the CPU still prepares the grid
  (`LightClusterGrid::Prepare`: the slices, each cluster's box, each light's view-space sphere and the clusters it can
  touch - linear work - and each depth slice's candidate lights, `PackGPUSliceLists`), uploads it as the transient
  `Light cluster input` buffer, and the pass (`GPULightClusters`) counts the lights of its slice's candidates touching
  each cluster with the CPU's exact float test, in light order, makes each cluster's first index with a prefix sum, and
  fills the lists into the `Light clusters` buffer the mesh passes read through their buffer texture
  (barrier: texture fetch). Its statistics come back asynchronously (a copy and a fence, a frame or two late). Without
  compute shaders, or with `Renderer3D::SetGPULightClusters(false)` (*Build clusters on the GPU* in the Render Graph
  window), the CPU builds the lists (`LightClusterGrid::Build`) - the GL 4.1 path and the oracle:
  `Renderer3D::SetLightClusterValidation(true)` reads every GPU build back and compares each cluster's list and the
  statistics with the CPU build (`LightClusterValidated` / `LightClusterMismatches`); the `ManyLights` and `OcclusionCity`
  render cases and `LightClustersGPUWayMatchesTheCPUBuild` require zero mismatches, and `ManyLights` renders both ways to
  the identical picture.
- **`Foliage culling`** (packed foliage, GL 4.3): the camera's and the sun's shadow cascades' instance sets
  (`OcclusionCulling`'s compute dispatches, or the CPU loop below GL 4.3), which the `Shadows` and `Opaque` passes used to
  start with; it writes the imported `Foliage instances` and is followed by the barrier for their instanced, indirect
  draws (vertex attrib, command - and buffer update / pixel buffer / texture update for the refill copies).
- **`Occlusion pyramid`** and **`Occlusion test`** ([Occlusion culling](#occlusion-culling)): the depth pyramid's levels
  and the visibility / indirect draw commands of phase two (barrier: command for the indirect draws, storage for the next
  level).

The Render Graph window marks compute passes with a gear icon and shows each pass's barrier (*Barrier after*: the
barrier's bits) and the graph's numbers of compute passes and barriers. Tests: `RenderGraphComputePasses*` (the barriers
of a graph without a GPU), the render cases above, `Tests/compute_passes_editor_test.py`.

### The Render Graph window

![The Render Graph window](images/rendering-render-graph-window.jpg)

*Showcase3D in the editor with temporal AA on: the viewport's graph (26 passes in execution order, what each reads and
writes, GPU and CPU milliseconds), its targets and the intermediate target viewer showing the TAA output.*

*Window > Render graph*: every graph the editor ran this frame (the viewport, the scene views, *Post-processing* of
previews), its passes in execution order (culled ones greyed, *Show culled*), the reads and writes of each, its GPU and CPU
time; its targets with size, attachment formats, the pooled framebuffer they got (equal numbers: aliased), their lifetime
(the first and last pass) and size; the transient targets' memory with and without aliasing and the pool's. A click on a
target opens it in the **intermediate target viewer**: any attachment (colour, depth, entity IDs - one colour per entity,
motion vectors - x 50 around grey), as the last pass that wrote it left it; HDR colour with an exposure. Viewing a target
keeps its passes from being culled. Automation: `ZAMIN_EDITOR_RENDER_GRAPH=1` opens the window,
`ZAMIN_EDITOR_RENDER_GRAPH_VIEW=Viewport/Velocity/0/motion` (graph / target / attachment or `depth` / `motion` or
`alpha`) chooses the viewed target. C++: `RenderGraphDebug`.

## Temporal anti-aliasing and upscaling

*Scene settings > Rendering > Temporal AA* (`PostProcessSettings::TemporalAA`, `TemporalAAFeedback` 0.75 .. 0.98, off by
default). Every frame the projection moves by a sub-pixel offset (a Halton 2, 3 sequence: 8 phases at full resolution, up
to 32 at a lower render scale - `TemporalAA::GetJitter`), and the `TAA resolve` pass blends the new picture with the last
frames' result:

- **Reprojection**: where a pixel's surface was last frame - the camera's motion from the closest depth around the pixel,
  or, for a mesh that moved (its transform, or a skinned mesh's joints, changed since the last frame), its **motion vector**
  from the `Velocity` pass (`MotionHistory` keeps every mesh's last transform and joints per view);
- **neighbourhood clipping**: the history is clipped to the mean ± 1.25 standard deviations of the 3x3 pixels around it
  (YCoCg), so a stale colour (a moved object, changed lighting) cannot linger;
- **disocclusion**: the resolved picture keeps each pixel's view depth; where the reprojected point's depth does not match
  (something else was in front last frame), off screen, after a camera cut (`TemporalAA::CutDistance`, `CutAngle`), a
  resize or a projection change, the history is dropped and the pixel starts from the current frame.

![Render scale 0.5: linear upscale and TAA](images/rendering-taa-upscale.jpg)

*Showcase3D at render scale 0.5: the linear upscale (left) and the temporal upscale (right) - the same number of rendered
pixels.*

**Upscaling.** With a render scale below 1 (*Rendering > Render scale*, 0.5 .. 1) and temporal AA on, the resolve writes
the view's full resolution (temporal upscaling): each output pixel takes the current frame's samples near it (a Gaussian of
their jittered positions) and the history accumulates the samples of many frames; the history may stray further from the
current neighbourhood (`1.25 x` the upscale factor). Bloom, tonemapping and FXAA then run at the output size. Without
temporal AA the render scale keeps the linear upscale.

**Quality levels**: *Project settings > Quality > Temporal AA* (`QualityLevel::TemporalAA`; off on the built-in *Low*)
turns a scene's temporal AA off on that level. Views that render one picture (thumbnails, previews), value debug views
(normals, albedo ...) and pixel-perfect upscaling never use it. Automation: `ZAMIN_EDITOR_TEMPORAL_AA=0 / 1`.

Limits: trails, text and tilemaps write no motion vectors (they rely on the camera's motion and the clipping); thin features well under a rendered pixel can break up at 50 % render scale; the resolve costs a full
screen pass (llvmpipe numbers: [Benchmarks.md](Benchmarks.md#the-render-graph-and-temporal-aa-p4)).

![TAA off and on](images/rendering-taa-on-off.jpg)

*Showcase3D in the editor viewport: temporal AA off (left) and on (right).*

### Motion vectors of transparent surfaces, particles and sprites

What does not write depth, or is drawn outside the mesh passes, writes its own motion into the velocity target (RGBA16F:
rg the motion in screen UV, b the surface's view depth, a 1 where a vector was written):

- **The rule** (`TemporalAA::SurfaceMotionAlpha` = 0.5): a surface writes its motion where its alpha - the material's
  alpha x its albedo texture's x the vertex / sprite colour's - is **at least 0.5**. There it is the surface the eye
  follows; thinner parts (soft particle edges, glass) keep the motion of what is behind them. The last surface drawn over
  a pixel wins (transparent meshes in their back-to-front order, quads in the order they were drawn).
- **Transparent meshes** (static and skinned) that moved since the last frame are drawn in the `Velocity` pass after the
  opaque ones, with an alpha-tested velocity shader, depth tested against the opaque depth, without writing depth.
- **Sprites and circles** (`Renderer2D`): a sprite whose transform changed since this view's last frame is drawn with a
  motion delta (`SurfaceMotion::SetDelta`); the 2D pass records those quads and the `Velocity (2D)` pass writes them after
  it (`SurfaceMotion::Draw`: the texture's alpha, a circle's ring).
- **Particles**: every particle keeps `PreviousPosition` (where it was before the last simulation step) and the system
  counts its steps (`SimulationSteps`); when exactly one step came since this view's last frame, each particle's quad
  carries its centre's motion (local-space systems with the emitter's previous transform).
- **The blue channel** carries the surface's view depth: the resolve compares it, not the depth buffer's (which a
  transparent surface does not write), with last frame's, so a transparent object's disocclusion drops its stale history.

Off: `TemporalAA::SetSurfaceMotionVectors(false)` (the render cases compare both). Statistics: `TransparentMotionMeshes`,
`SurfaceMotionQuads`. Render cases `TAAGhostingTransparent` (a checkered cube at alpha 0.85 moving across stripes),
`TAAGhostingParticles` (a moving local-space cloud of 220 particles) and `TAAGhostingSprite` (a moving checkered sprite)
measure the error behind the mover, on it and over its sweep against the plain frame, with and without the vectors:

| Case (llvmpipe) | behind it | on it | its sweep |
|---|---|---|---|
| Transparent, without -> with | 3.57 -> 2.89 | 19.4 -> 16.1 | 9.08 -> 7.46 |
| Particles, without -> with | 2.78 -> 2.36 | 7.93 -> 4.84 | 4.49 -> 3.14 |
| Sprite, without -> with | 2.70 -> 2.70 | 14.0 -> 16.2 | 6.60 -> 7.39 |

Limits: a particle's vector is its centre's motion (not its growth or spin); a system that did not step exactly once
since the view's last frame (paused, slowed below the frame rate, two views) writes none; parallax-repeated sprites,
trails, text and tilemaps write none. Sprites already write depth, so their disocclusion worked before - their vector
makes the history follow their detail, which the bilinear history sample softens: no measured gain (the case only
requires no worse trail behind it).

## Clustered lights and occlusion culling

![Night City with the light cluster heatmap](images/rendering-light-clusters.jpg)

*Projects/NightCity in the editor (Play): the light cluster heatmap over the viewport and in the Render Graph window's
viewer - each pixel coloured by the number of lights its cluster lists.*

### Clustered lights

Every 3D scene's point and spot lights (up to `Renderer3D::MaxLocalLights` = 4 096) are sorted into a grid of clusters
(`LightClusterGrid`, `Zamin/Renderer/LightClusters.h`): the view cut into 16 x 9 screen tiles and 24 depth slices
(logarithmic from the near plane to the farthest depth a light reaches; even slices for an orthographic camera). A light
is listed in every cluster its range sphere touches - conservatively (the cluster boxes are a little wider than the
tiles and slices, so a fragment on a boundary never misses a light) and in ascending light order, so a pixel adds
exactly the lights a plain loop over all of them would add, in the same order (the `ManyLights` and `OcclusionCity`
render cases compare with a 1 x 1 x 1 grid - the plain loop - and get identical pictures). The mesh shader finds a
fragment's cluster from `gl_FragCoord` and its view depth and reads the lights, the cluster records and the index lists
from one buffer texture (`usamplerBuffer` on texture unit 15: OpenGL 4.1, no compute shader needed).

In a view's frame graph the clusters are a **buffer resource** of the graph (`RenderGraph::CreateBuffer`, a
`RenderGraphBufferDesc`): the `Light clusters` pass uploads it, the `Opaque` and `Transparent` passes read it, and
transient buffers alias like targets (two scenes' cluster buffers share one GL buffer when their lifetimes do not
overlap; `RenderBufferPool`). The grid is built on the CPU at recording (`LightClusterStats`: lights, the visible ones,
references, the longest list, dropped references, milliseconds) or, on GL 4.3, by the `Light cluster build` compute pass
([Compute passes](#compute-passes)).

Limits: a cluster lists at most 256 lights (`LightClusterGrid::MaxLightsPerCluster`) and a frame at most 2^20
references (fewer when the driver's `GL_MAX_TEXTURE_BUFFER_SIZE` is small): what goes past is counted in
`LightClusterOverflow` (the Statistics window says so) and those lights are missing in that cluster. A spot light is
clustered by its range sphere (its cone does not cut clusters). A light record is four texels (position + range,
radiance + inner cosine, direction + outer cosine, and its shadow's first view + 1 - 0 for none): shadowed point and spot
lights are looked up in the same loop ([Local light shadows](#local-light-shadows)).

### Occlusion culling

In a view's frame graph, a 3D scene with at least `Renderer3D::MinOcclusionCandidates` (48) meshes inside the frustum
draws its opaque surfaces in **two phases**:

1. `Opaque` draws the occluders: the meshes the view's last depth pyramid (`OcclusionHistory`, kept by `ViewFrame`) shows;
   where it knows nothing (a mesh off its picture: the first frame, a camera cut, a sharp turn) the meshes that are
   large on the screen or near the camera, and terrain;
2. `Occlusion pyramid` reduces that depth to a quarter-size R32F target (the farthest depth of every 4 x 4 pixels) and,
   **on the GPU** (the default where compute shaders exist: GL 4.3 or the ARB extensions), builds every further level in
   a compute pass into one buffer (`Occlusion pyramid levels`); `Occlusion test`, another compute pass, tests each tested
   mesh's box (`Occlusion boxes`) against it in double precision with the CPU test's exact formulas, writes the visibility
   (`Occlusion visibility`) and the draw commands of phase two (`Occlusion draw commands`: instance counts, and each
   instanced batch's instances compacted in order) - nothing is read back in the middle of the frame;
3. `Opaque (occlusion tested)` draws the tested meshes with `glDrawElementsIndirect` from those commands (the transparent
   pass too): a hidden mesh is an indirect draw of zero instances.

The test's results go back to the CPU **asynchronously** (a pixel buffer and a fence, read a frame or more later:
`OcclusionHistory`) - only for the statistics, the overlay and how many frames phase one skips. Without compute shaders,
or with `Renderer3D::SetGPUOcclusion(false)` (*Test on the GPU* in the Render Graph window), the **readback path** runs
instead: the pyramid is read back (`HiZBuilder`: a wait for the GPU) and built and tested on the CPU (`HiZBuffer`) - the
other meshes, the transparent ones, every HLOD proxy of a streamed world (`WorldHLODBatch`), every foliage HLOD cell and
each packed foliage batch as a whole. On the GPU path, HLOD proxies, foliage HLOD cells and foliage batches are drawn in
phase one (untested).

The test is **conservative**: a box is hidden only when every pixel it can cover (its projected rectangle and one more
pixel on every side) already holds a depth nearer than the box's nearest corner by more than the 24-bit depth step; a
box crossing the near plane is never hidden. Because phase two tests against *this* frame's depth, a fast camera or a
disocclusion never drops a visible object - a stale history only makes phase one bigger
(`OcclusionPyramidNeverCullsAVisibleBox` checks the test against a per-pixel ray-cast oracle; `OcclusionCity` renders a
fast fly-through with a sharp turn and compares every frame with occlusion culling off: identical, on the GPU path and on
the readback path). The GPU test has a CPU oracle of its own: `OcclusionDrawList::Resolve` gives the same pyramid and
boxes the CPU test and must give the same visibility and commands (`OcclusionDrawListMatchesTheBoxTestAndPacksInOrder`);
`Renderer3D::SetOcclusionValidation(true)` reads every GPU test back and compares it with that oracle
(`OcclusionValidated` / `OcclusionMismatches`; `OcclusionCity` requires zero mismatches). Frustum culling runs
first; shadow casters, the velocity pass and picking are not affected (a hidden mesh still casts its shadow).

Turning it off: `Renderer3D::SetOcclusionCulling(false)`, `ZAMIN_EDITOR_OCCLUSION=0`, the Render Graph window's switch.
Scenes drawn outside a frame graph (thumbnails, previews), the wireframe-only view and scenes with fewer than 48 meshes in
the frustum keep one opaque pass.

Limits: on llvmpipe (the only driver measured) the compute passes run on the CPU too, after phase one's rasterization,
so the GPU path costs about what the readback did ([Benchmarks.md](Benchmarks.md#large-scenes-clustered-lights-and-occlusion-culling-zaminbench---large-scene));
the gain - no wait in the middle of the frame - is for a real GPU and is not measured. The statistics' culled count is a
frame or more late on the GPU path. Packed foliage instances are not tested one by one (on the GPU path not even their
batch); skinned meshes are tested with their conservative bounds.

### The debug views

*Window > Render graph* has a **Light clusters and occlusion** section (closed at first): the occlusion culling switch, **Test on
the GPU** (off: the readback path), **Light cluster
heatmap** (each pixel's cluster coloured by its light count - dark blue one, through cyan, green and yellow, to red at 32
or more; dark: none) and **Occlusion boxes** (the tested meshes' boxes over the viewport: red culled, green drawn), and
the last frame's numbers (clusters, occlusion - with the GPU test's indirect draws and how late its count is - and local
shadows). The heatmap is a pass and a target of the graph (`Light cluster heatmap`, blended over the
picture by `Light cluster overlay`) that the intermediate target viewer shows; so is `Occlusion pyramid` (the R32F
pyramid's first level); the `Light clusters` buffer is listed with its size. The Statistics window has *Light clusters*
and *Occlusion* rows. Automation: `ZAMIN_EDITOR_LIGHT_CLUSTERS=1`, `ZAMIN_EDITOR_OCCLUSION_OVERLAY=1`; C++:
`Renderer3D::SetLightClusterOverlay`, `Renderer3D::SetOcclusionOverlay`.

![Occlusion boxes](images/rendering-occlusion-boxes.jpg)

*The occlusion boxes in Night City: the courtyard props and the blocks behind the next towers are culled (red); what the
street shows is drawn (green).*

### The stress sample

`Projects/NightCity` (C++ gameplay): a 16 x 16 block city of towers and walls around closed courtyards with props in them,
1 957 street lamps and neon spots (`Source/CityLayout.h`, built by the `CityDirector` script when the game starts; the
lamps flicker) and a fast fly-through along the streets with sharp turns (`CityFlythrough`). The lamps and neon spots
cast shadows (`CityDirector::Shadows`, static: each tile drawn once until its size changes); the budget shadows the 8
closest. Keys: Space stop / go on, O occlusion culling, L the heatmap, B the occlusion boxes, H the lamps' shadows. The render tests and `ZaminBench --large-scene` build the same
city; the numbers: [Benchmarks.md](Benchmarks.md#large-scenes-clustered-lights-and-occlusion-culling-zaminbench---large-scene).

## Local light shadows

![Point and spot light shadows](images/rendering-local-shadows.jpg)

*A spot light's and a point light's shadows (the `SpotShadow` and `PointShadow` render cases).*

A point or spot light casts shadows when its **Casts shadows** (`CastShadows`) is on - off by default, so existing scenes
look as they did. Each frame, `LocalShadowPlanner` (`Zamin/Renderer/LocalShadows.h`, no GPU needed) decides:

- **which lights** get one: those whose range touches the view, by score `ShadowPriority / (1 + d / range)` (d the camera's
  distance to the light's range sphere, 0 inside it) - the closest and the most important first; the best
  `ShadowSettings::LocalLights` (default 8, at most 16) of them. The others light without a shadow (counted as left out);
- **where** in the **local shadow atlas** (`LocalAtlasSize` texels, DEPTH32F, made when a scene first needs it): a spot
  light gets one perspective view (its cone plus 2 degrees on each side), a point light the six faces of a cube (+X -X +Y -Y
  +Z -Z, 90 degrees each) as one 3 x 2 block. Tiles are an eighth of the atlas while the camera is within twice the light's
  range and halve as it gets farther (a quarter of that at least); a light that does not fit is tried at half the size,
  then left out (`NoRoom`);
- **what to draw**: a light with **Static shadow** (`StaticShadow`) keeps its tiles while its position, direction, range,
  cone and tile size do not change and nothing has been drawn over them - its views are not drawn again. Things that move
  in a static light's range do not update its shadow.

The `Local shadows` pass of the view's frame graph draws each view into its tile (cleared first; the casters inside the
view - opaque and cutout meshes with `CastShadows`, instanced; packed foliage is not drawn into local shadows) and writes
the imported `Local shadow atlas`; `Opaque` and `Transparent` read it. In the mesh shader, the clustered light loop reads a
light's first view from its record (0: no shadow); a point light picks the cube face of the largest axis from the light.
The fragment is offset along its normal (`NormalBias`) and towards the light by the tile's texel size at that distance
(instead of a depth bias: the views are perspective), then filtered with the scene's `Filter` (hard, PCF 3x3, PCF 5x5,
Poisson) inside the tile.

In the editor: the Point / Spot Light inspector has *Casts shadows*, *Shadow priority*, *Static shadow* and the last
frame's status (in the atlas at N px, kept, or left out); *Scene settings > Shadows* the budget and the atlas size; the
Render Graph window the numbers, and the intermediate target viewer shows `Local shadow atlas` with each shadowed light's
tiles outlined (yellow drawn this frame, cyan kept). `RenderStatistics`: `LocalShadowCandidates`, `LocalShadowLights`,
`LocalShadowSkipped`, `LocalShadowCached`, `LocalShadowViews`, `LocalShadowCasters`, `LocalShadowMilliseconds`.

Tests: `LocalShadows*` and `LightShadowSettingsSaveOnlyWhenSet` (selection, packing, cache and the views' matrices
against oracles; saving), the render cases `SpotShadow`, `PointShadow` (each also checked against the same scene without
the shadow: darker where a caster blocks the light, never brighter) and `ManyShadowedLights` (24 shadowed lights, the
budget of 8, the static ones kept on the second frame), `Tests/local_shadows_editor_test.py`, the `city-shadows` case of
`ZaminBench --large-scene`.

Limits: the atlas sits on texture unit 16, past the OpenGL 4.1 minimum of 16 units (the terrain shader uses all 16):
on a GPU with only 16 fragment units (`Renderer3D::AreLocalShadowsSupported()` false; every desktop GPU of the GL 4.x
generation has 32) point and spot lights cast no shadows. A light's shadow ends at its range and at the near plane (1 %
of the range); cube faces are filtered within their own tile (a texel-wide seam is possible on a face edge); spot cones
wider than 83 degrees are cut at 170 degrees of view. No contact hardening or soft (PCSS) shadows; one budget for all views of a frame (each view plans its own).
