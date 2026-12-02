#!/usr/bin/env python3
"""Texture residency samples (docs/Rendering.md#texture-residency): two projects whose large textures exceed their
texture budget many times over, so mip streaming has to keep them within it.

    python3 Tools/samples/gen_texture_residency.py            writes Projects/TextureResidency2D and TextureResidency3D

TextureResidency2D - an orthographic 2D board: 16 sprites of 2048 x 2048 px and a tilemap whose 2048 px tileset has
    16 x 16 tiles of 128 px. A Visual Script graph (Scripts/Board.zgraph) pans and zooms the board (its scale goes from
    0.4 to 6), so sprites come into view at every on-screen size. 17 textures of 16.8 MB each with their mips (RGB8):
    285 MB whole against a 48 MiB budget (the High level; Low 24, Medium 32, Ultra 96).
TextureResidency3D - a gallery hall: 12 picture panels and the floor with their own 2048 px textures, a terrain at the end
    of the hall with two 2048 px layers (metre tiling). A graph (Scripts/Flythrough.zgraph) flies the camera down the hall
    and back. 15 textures, 252 MB whole against a 64 MiB budget (High; Low 32, Medium 48, Ultra 128).

Every texture is a picture with a large two-digit number (readable at any mip), a checkerboard, and a fine grid and
dots that only the finest mips show - a texture drawn at a coarser level than its screen size asks for looks soft, never
empty. Game logic is Visual Script only. Thumbnail.jpg (not generated) is a screenshot of the Player. Requirements:
Python 3.9+ and numpy.
"""
import colorsys
import json
import math
import os
import struct
import sys
import zlib

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import samplekit as kit  # noqa: E402

SIZE = 2048
SEGMENTS = {0: "1111110", 1: "0110000", 2: "1101101", 3: "1111001", 4: "0110011", 5: "1011011", 6: "1011111", 7: "1110000", 8: "1111111",
            9: "1111011"}


def picture(size, index, hue, tile_grid=0):
    """An RGB picture (uint8, rows top first): banded gradient, checkerboard, fine grid and dots, the index in big digits."""
    y, x = np.mgrid[0:size, 0:size].astype(np.float32) / size
    c0 = np.array(colorsys.hsv_to_rgb(hue, 0.55, 0.85), np.float32)
    c1 = np.array(colorsys.hsv_to_rgb((hue + 0.12) % 1.0, 0.7, 0.45), np.float32)
    t = (np.floor((0.6 * x + 0.4 * y) * 8) / 8)[..., None]
    img = c0 + (c1 - c0) * t
    checker = ((np.floor(x * 8) + np.floor(y * 8)) % 2)[..., None]
    img = img * (0.88 + 0.12 * checker)
    px, py = (x * size).astype(np.int32), (y * size).astype(np.int32)
    img = np.where(((px % 16 == 0) | (py % 16 == 0))[..., None], img * 0.55, img)
    img = np.where(((px % 64 < 3) & (py % 64 < 3))[..., None], 1.0, img)
    if tile_grid:
        cell = size // tile_grid
        img = np.where(((px % cell < 4) | (py % cell < 4))[..., None], img * 0.3, img)

    def digit(img, d, ox, oy, w, h, th):
        rects = [(ox, oy, w, th), (ox + w - th, oy, th, h / 2), (ox + w - th, oy + h / 2, th, h / 2), (ox, oy + h - th, w, th),
                 (ox, oy + h / 2, th, h / 2), (ox, oy, th, h / 2), (ox, oy + h / 2 - th / 2, w, th)]
        for on, (rx, ry, rw, rh) in zip(SEGMENTS[d], rects):
            if on == "1":
                inside = ((x >= rx) & (x < rx + rw) & (y >= ry) & (y < ry + rh))[..., None]
                img = np.where(inside, np.array([0.97, 0.97, 0.92], np.float32), img)
        return img

    img = digit(img, (index // 10) % 10, 0.22, 0.25, 0.25, 0.5, 0.06)
    img = digit(img, index % 10, 0.53, 0.25, 0.25, 0.5, 0.06)
    return (np.clip(img, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)


def write_png_rgb(path, rgb):
    """An RGB PNG with the "Sub" filter on every row (the pictures are flat bands: small files)."""
    kit.ensure_dir(os.path.dirname(path))
    h, w, _ = rgb.shape
    rows = []
    for y in range(h):
        row = rgb[y].astype(np.int16)
        diff = np.concatenate([row[:1], row[1:] - row[:-1]]).astype(np.uint8)
        rows.append(b"\x01" + diff.tobytes())

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(b"".join(rows), 9))
                + chunk(b"IEND", b""))


def texture(assets, project, rel, index, hue, tile_grid=0, settings=None):
    write_png_rgb(os.path.join(assets, rel), picture(SIZE, index, hue, tile_grid))
    imports = {"Filter": "Linear", "Wrap": "Repeat", "Mipmaps": True, "sRGB": True}
    imports.update(settings or {})
    kit.write_zmeta(assets, rel, "Texture", imports, project)
    return rel


class Graph:
    """A Visual Script graph (format 10) built node by node."""

    def __init__(self):
        self.nodes, self.links, self.variables = [], [], {}

    def node(self, kind, x, y, **inputs):
        self.nodes.append({"ID": len(self.nodes) + 1, "Kind": kind, "X": x, "Y": y, "Inputs": inputs})
        return len(self.nodes)

    def link(self, a, out, b, pin):
        self.links.append({"From": a, "Output": out, "To": b, "Input": pin})

    def json(self):
        return {"Format": "Zamin.VisualGraph", "Version": 10, "Nodes": self.nodes, "Links": self.links, "Variables": self.variables}

    # value(t) = offset + amplitude * sin(rate * t + phase), as a node's output.
    def wave(self, time, x, y, rate, amplitude, offset, phase=0.0):
        angle = self.node("Multiply", x, y, B=rate)
        self.link(time, "Value", angle, "A")
        shifted = self.node("Add", x + 200, y, B=phase)
        self.link(angle, "Value", shifted, "A")
        sine = self.node("Sin", x + 400, y)
        self.link(shifted, "Value", sine, "A")
        scaled = self.node("Multiply", x + 600, y, B=amplitude)
        self.link(sine, "Value", scaled, "A")
        out = self.node("Add", x + 800, y, B=offset)
        self.link(scaled, "Value", out, "A")
        return out


def clock(g):
    """Event.Update -> T += delta; returns (the Then of the setter, the new T)."""
    g.variables["T"] = {"Type": "Number", "Default": 0}
    update = g.node("Event.Update", 0, 0)
    t = g.node("Get.Number", 0, 200, Name="T")
    add = g.node("Add", 260, 200)
    g.link(t, "Value", add, "A")
    g.link(update, "Delta", add, "B")
    set_t = g.node("Set.Number", 260, 0, Name="T")
    g.link(update, "Then", set_t, "In")
    g.link(add, "Value", set_t, "Value")
    return set_t, add


def board_graph():
    """The 2D board's pan and zoom: scale 3.2 + 2.8 sin(0.35 t) (0.4 .. 6), the board moved so the camera looks along
    it (x) and across its two rows (y) at that scale."""
    g = Graph()
    then, t = clock(g)
    scale = g.wave(t, 520, 300, 0.35, 2.8, 3.2, -1.2)
    px = g.wave(t, 520, 500, 0.11, -11.0, 0.0)
    py = g.wave(t, 520, 700, 0.23, -2.6, 1.0)
    sx = g.node("Multiply", 1600, 500)
    g.link(px, "Value", sx, "A")
    g.link(scale, "Value", sx, "B")
    sy = g.node("Multiply", 1600, 700)
    g.link(py, "Value", sy, "A")
    g.link(scale, "Value", sy, "B")
    position = g.node("MakeVec3", 1850, 500)
    g.link(sx, "Value", position, "X")
    g.link(sy, "Value", position, "Y")
    move = g.node("SetPosition", 2100, 0)
    g.link(then, "Then", move, "In")
    g.link(position, "Value", move, "Vector")
    size = g.node("MakeVec3", 1850, 300, Z=1)
    g.link(scale, "Value", size, "X")
    g.link(scale, "Value", size, "Y")
    grow = g.node("SetScale", 2350, 0)
    g.link(move, "Then", grow, "In")
    g.link(size, "Value", grow, "Vector")
    return g.json()


def flythrough_graph():
    """The 3D camera: down the hall to the terrain and back - z = -52 + 50 sin(0.1 t - pi/2), a slow sideways sway."""
    g = Graph()
    then, t = clock(g)
    z = g.wave(t, 520, 300, 0.1, 50.0, -52.0, -math.pi / 2)
    x = g.wave(t, 520, 500, 0.27, 2.2, 0.0)
    position = g.node("MakeVec3", 1600, 400, Y=2.6)
    g.link(x, "Value", position, "X")
    g.link(z, "Value", position, "Z")
    move = g.node("SetPosition", 1850, 0)
    g.link(then, "Then", move, "In")
    g.link(position, "Value", move, "Vector")
    return g.json()


def quality(budgets, default="High"):
    names = ["Low", "Medium", "High", "Ultra"]
    return {"Default": default, "Levels": [{"Name": n, "TextureBudgetMiB": b} for n, b in zip(names, budgets)]}


def project_file(path, name, description, budgets):
    kit.write_json(path, {
        "Version": 2,
        "Project": {"Name": name, "StartScene": "Scenes/Main.zscene", "AssetDirectory": "Assets", "EngineVersion": "0.1.0",
                    "Description": description, "Thumbnail": "Thumbnail.jpg"},
        "Player": {"Product": "Zamin " + name, "Width": 1280, "Height": 720, "VSync": True},
        "Quality": quality(budgets),
        "BuildScenes": [{"Path": "Scenes/Main.zscene", "Enabled": True}],
        "Export": {"ExcludeUnusedAssets": True}})


def readme(path, title, text):
    kit.write_text(path, f"# {title}\n\n{text}\n\nGenerated by `Tools/samples/gen_texture_residency.py`; see docs/Rendering.md (Texture residency).\n")


def make_2d():
    name = "TextureResidency2D"
    root = kit.project_dir(name)
    assets = os.path.join(root, "Assets")
    sprites = [texture(assets, name, f"Textures/Board/panel_{i:02d}.png", i, (i * 0.0625) % 1.0) for i in range(16)]
    tileset = texture(assets, name, "Textures/tileset.png", 99, 0.55, tile_grid=16)
    kit.write_text(os.path.join(assets, "Scripts/Board.zgraph"), json.dumps(board_graph(), indent=1) + "\n")
    kit.write_zmeta(assets, "Scripts/Board.zgraph", "VisualGraph", {}, name)
    scene = kit.SceneBuilder("Main", 7000)
    scene.settings = kit.settings_2d(vignette=0.15, bloom=(1.2, 0.5, 0.3))
    scene.entity("Main Camera", pos=(0, 0, 10), Camera=kit.camera_ortho(5, clear=(0.05, 0.06, 0.09, 1)))
    board = scene.entity("Board", NativeScript={"Class": "Zamin.VisualGraph", "Enabled": True,
                                                "Fields": {"Graph": {"Type": "String", "Value": "Scripts/Board.zgraph"}}})
    for i, rel in enumerate(sprites):
        col, row = i % 8, i // 8
        scene.entity(f"Panel {i:02d}", parent=board, pos=(-14.7 + col * 4.2, 2.3 - row * 4.2, 0), scale=(4, 4, 1),
                     SpriteRenderer=kit.sprite(rel, order=1))
    width, height = 32, 6
    tiles = [((x * 7 + y * 13) % 256) for y in range(height) for x in range(width)]
    scene.entity("Ground tiles", parent=board, pos=(-16, -10.5, 0), Tilemap={
        "Tileset": tileset, "PixelArt": False, "TilesetColumns": 16, "TilesetRows": 16, "Width": width, "Height": height, "TileSize": 1.0,
        "Layers": [{"Name": "Ground", "Visible": True, "Collision": False, "SortingOrder": 0, "Opacity": 1.0, "Tiles": tiles}],
        "Color": [1, 1, 1, 1], "SortingOrder": -10, "Collision": False, "Friction": 0.0})
    scene.save(assets, "Scenes/Main.zscene", name)
    project_file(os.path.join(root, name + ".zproject"), name,
                 "Texture residency in 2D: 16 sprites and a tileset of 2048 px (285 MB with mips) streamed within a 48 MiB budget.",
                 [24, 32, 48, 96])
    readme(os.path.join(root, "README.md"), name,
           "A 2D board of sixteen 2048 x 2048 sprites and a 2048 px tileset, panned and zoomed by `Scripts/Board.zgraph`. Their mip "
           "chains are 285 MB; the High quality level's texture budget is 48 MiB, so the sprites keep only the mips their on-screen "
           "size asks for (Window > Texture Residency, the viewport's mip debug view).")
    return root


def make_3d():
    name = "TextureResidency3D"
    root = kit.project_dir(name)
    assets = os.path.join(root, "Assets")
    panels = [texture(assets, name, f"Textures/Gallery/painting_{i:02d}.png", 20 + i, (0.03 + i * 0.083) % 1.0) for i in range(12)]
    floor = texture(assets, name, "Textures/floor.png", 50, 0.08)
    grass = texture(assets, name, "Textures/Terrain/meadow.png", 60, 0.28)
    rock = texture(assets, name, "Textures/Terrain/cliff.png", 61, 0.07)
    kit.write_text(os.path.join(assets, "Scripts/Flythrough.zgraph"), json.dumps(flythrough_graph(), indent=1) + "\n")
    kit.write_zmeta(assets, "Scripts/Flythrough.zgraph", "VisualGraph", {}, name)
    scene = kit.SceneBuilder("Main", 9000)
    scene.settings = {"DrawSky": True, "Ambient": 0.55, "Exposure": 1.0,
                      "Post": {"Tonemap": 1, "Bloom": False, "Vignette": 0.1, "FXAA": False}}
    scene.entity("Camera", pos=(0, 2.6, -2), rot=(-0.08, 0, 0), Camera=kit.camera_persp(1.0, near=0.1, far=400, clear=(0.45, 0.6, 0.8, 1)),
                 NativeScript={"Class": "Zamin.VisualGraph", "Enabled": True, "Fields": {"Graph": {"Type": "String", "Value": "Scripts/Flythrough.zgraph"}}})
    scene.entity("Sun", rot=(-0.9, 0.5, 0), DirectionalLight=kit.dir_light(intensity=2.6, shadows=False))
    scene.entity("Floor", pos=(0, -0.1, -40), scale=(14, 0.2, 84), MeshRenderer=kit.mesh("Cube", albedo_map=floor, tiling=(1, 6), roughness=0.8))
    for i, rel in enumerate(panels):
        side = -1 if i % 2 == 0 else 1
        z = -6 - (i // 2) * 12
        scene.entity(f"Painting {i:02d}", pos=(side * 6.6, 3.2, z), rot=(0, side * math.pi / 2, 0), scale=(6, 6, 0.3),
                     MeshRenderer=kit.mesh("Cube", albedo_map=rel, roughness=0.7))
    resolution = 33
    heights = [round(2.0 + 3.0 * math.sin(x * 0.31) * math.cos(z * 0.23), 3) for z in range(resolution) for x in range(resolution)]
    layer = lambda rel, tint: {"Color": tint, "Texture": rel, "Tiling": 0.2, "NormalMap": "", "MaskMap": "", "Roughness": 0.9, "Metallic": 0.0,
                               "Occlusion": 1.0, "NormalStrength": 1.0}
    paint = [{"Index": i, "Weight": [0.0, 1.0, 0.0, 0.0]} for i in range(resolution * resolution) if (i % resolution + i // resolution) % 5 < 2]
    scene.entity("Meadow", pos=(-30, -1.5, -150), Terrain={
        "Resolution": resolution, "Size": [60.0, 60.0], "HeightLimit": 20.0, "Collision": False, "Heights": heights, "LODEnabled": True,
        "LockBorderLOD": False, "LODDistanceScale": 1.0, "Layers": [layer(grass, [1, 1, 1]), layer(rock, [1, 1, 1])], "Paint": paint})
    scene.save(assets, "Scenes/Main.zscene", name)
    project_file(os.path.join(root, name + ".zproject"), name,
                 "Texture residency in 3D: a gallery hall and a terrain with 15 textures of 2048 px (252 MB with mips) streamed within a 64 MiB budget.",
                 [32, 48, 64, 128])
    readme(os.path.join(root, "README.md"), name,
           "A gallery hall with twelve 2048 x 2048 paintings, a 2048 px floor and a terrain with two 2048 px layers, flown through by "
           "`Scripts/Flythrough.zgraph`. Their mip chains are 252 MB; the High quality level's texture budget is 64 MiB. The export "
           "cooks them to BC1 mip chains (2.8 MB each).")
    return root


if __name__ == "__main__":
    for made in (make_2d(), make_3d()):
        print("written:", made)
