#!/usr/bin/env python3
"""WorldScale: a large streamed 3D world (world partition v2, docs/Terrain.md#world-partition-v2) - deterministic.

    python3 Tools/samples/gen_world_scale.py                       # Projects/WorldScale, 8 x 8 cells (the committed seed)
    python3 Tools/samples/gen_world_scale.py --size 32 --out /tmp/w # a 32 x 32 world (tests, ZaminBench --world)

Every cell (64 x 64 m) is one .zscene: a terrain tile (17 x 17 heights sampled from one continuous field on absolute
coordinates, so neighbours share their edges exactly) with a static mesh collider, a packed foliage patch (cones and
cubes with HLOD) and --props props (rocks, crates, posts, lamps; a third of them with static colliders). Every
eighth cell (per axis) has a waystone on the "landmarks" layer that is always loaded. The anchor scene has the
camera (a Streaming Source) and the sun. The definition turns on the partition v2 policy: view direction priority,
measured budgets with eviction, cell state persistence. Standard library only; the same arguments write the same
bytes. 32 x 32 with 32 props: 1024 cells, ~36 000 entities, ~16 MB on disk - generated where it is needed, not
committed.
"""
import argparse
import json
import math
import os
import random

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CELL = 64.0
RES = 17


def height(x, z):
    """One continuous height field: rolling hills, a ridge and small bumps (metres)."""
    return (6.0 * math.sin(x * 0.011) * math.cos(z * 0.013) + 3.0 * math.sin((x + 2 * z) * 0.027) +
            1.2 * math.sin(x * 0.07 + 1.3) * math.sin(z * 0.061 + 0.4) + 9.0)


def compact(doc):
    """JSON with number lists on one line (as the other generators)."""
    return json.dumps(doc, separators=(",", ":"))


def uuid(*parts):
    """A stable 63-bit id from its parts."""
    h = 1469598103934665603
    for p in parts:
        for b in str(p).encode():
            h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
        h = ((h ^ 0x2F) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return (h & 0x3FFFFFFFFFFFFFFF) or 1


def cell_scene(cx, cz, props, rng):
    ox, oz = cx * CELL, cz * CELL
    step = CELL / (RES - 1)
    heights = [round(height(ox + i * step, oz + j * step), 3) for j in range(RES) for i in range(RES)]
    entities = [{
        "Entity": uuid("terrain", cx, cz), "Tag": "Terrain %d,%d" % (cx, cz),
        "Transform": {"Translation": [0, 0, 0], "Rotation": [0, 0, 0], "Scale": [1, 1, 1]},
        "Rigidbody3D": {"BodyType": "Static"},
        "Terrain": {"Resolution": RES, "Size": [CELL, CELL], "HeightLimit": 128, "Collision": True, "LODEnabled": True,
                    "LockBorderLOD": True, "Heights": heights,
                    "Layers": [{"Color": [0.24, 0.42, 0.18]}, {"Color": [0.4, 0.3, 0.17]}, {"Color": [0.47, 0.47, 0.5]}, {"Color": [0.76, 0.68, 0.45]}]},
        "MeshCollider3D": {}}]
    instances = []
    for _ in range(96):
        x, z = rng.uniform(1, CELL - 1), rng.uniform(1, CELL - 1)
        instances.append({"Position": [round(x, 2), round(height(ox + x, oz + z), 2), round(z, 2)],
                          "Rotation": [0, round(rng.uniform(0, 6.283), 3), 0], "Scale": round(rng.uniform(0.7, 1.4), 2)})
    entities.append({
        "Entity": uuid("foliage", cx, cz), "Tag": "Foliage",
        "Transform": {"Translation": [0, 0, 0], "Rotation": [0, 0, 0], "Scale": [1, 1, 1]},
        "Foliage": {"NearType": "Cone", "FarType": "Cube", "Tint": [0.25, 0.55, 0.2, 1], "LODDistance": 40, "CullDistance": 220,
                    "Hysteresis": 0.1, "Backend": 0, "CastShadows": False, "HLODDistance": 120, "HLODFade": 8, "HLODCellSize": 32,
                    "Instances": instances}})
    kinds = [("Rock", "Sphere", [0.45, 0.44, 0.42, 1]), ("Crate", "Cube", [0.55, 0.38, 0.2, 1]),
             ("Post", "Cylinder", [0.35, 0.3, 0.26, 1]), ("Lamp", "Cone", [0.9, 0.75, 0.3, 1])]
    for n in range(props):
        name, mesh, albedo = kinds[n % len(kinds)]
        x, z = rng.uniform(2, CELL - 2), rng.uniform(2, CELL - 2)
        s = round(rng.uniform(0.6, 2.2), 2)
        prop = {"Entity": uuid("prop", cx, cz, n), "Tag": name,
                "Transform": {"Translation": [round(x, 2), round(height(ox + x, oz + z) + s * 0.5, 2), round(z, 2)],
                              "Rotation": [0, round(rng.uniform(0, 6.283), 3), 0], "Scale": [s, s, s]},
                "MeshRenderer": {"Mesh": mesh, "Albedo": albedo, "Roughness": 0.8}}
        if n % 3 == 0:
            prop["Rigidbody3D"] = {"BodyType": "Static"}
            prop["BoxCollider3D"] = {"HalfExtents": [0.5, 0.5, 0.5]}
        entities.append(prop)
    return {"Scene": "Cell %d,%d" % (cx, cz), "Version": 5, "Entities": entities}


def landmark_scene(cx, cz):
    ox, oz = cx * CELL, cz * CELL
    return {"Scene": "Waystone %d,%d" % (cx, cz), "Version": 5, "Entities": [{
        "Entity": uuid("waystone", cx, cz), "Tag": "Waystone",
        "Transform": {"Translation": [CELL / 2, height(ox + CELL / 2, oz + CELL / 2) + 6, CELL / 2], "Rotation": [0, 0, 0], "Scale": [2, 12, 2]},
        "MeshRenderer": {"Mesh": "Cylinder", "Albedo": [0.35, 0.65, 0.95, 1], "Emission": [0.2, 0.45, 0.9], "EmissionStrength": 1.5, "Roughness": 0.3},
        "Rigidbody3D": {"BodyType": "Static"}, "BoxCollider3D": {"HalfExtents": [0.5, 0.5, 0.5]}}]}


def flythrough_graph(centre, radius, speed):
    """Scripts/Flythrough.zgraph (format 10): the camera circles the world's centre at `speed` m/s facing its way, and
    counts the cells the world loads and unloads (Event.WorldCellLoaded / Unloaded) - World.IsCellLoaded tells whether
    the cell under it is in. The path is in world coordinates: the scene position is the world position minus
    World.GetOrigin (the floating origin moves the scene back every FloatingOriginDistance; Event.WorldOriginShifted
    counts the moves)."""
    nodes, links = [], []

    def n(kind, x, y, **inputs):
        nodes.append({"ID": len(nodes) + 1, "Kind": kind, "X": x, "Y": y, "Inputs": inputs})
        return len(nodes)

    def l(a, out, b, pin):
        links.append({"From": a, "Output": out, "To": b, "Input": pin})

    update = n("Event.Update", 0, 0)
    t = n("Get.Number", 0, 200, Name="T")
    add = n("Add", 260, 200)
    l(t, "Value", add, "A")
    l(update, "Delta", add, "B")
    set_t = n("Set.Number", 260, 0, Name="T")
    l(update, "Then", set_t, "In")
    l(add, "Value", set_t, "Value")
    angle = n("Multiply", 520, 200, B=speed / radius)
    l(add, "Value", angle, "A")
    cos, sin = n("Cos", 780, 160), n("Sin", 780, 300)
    l(angle, "Value", cos, "A")
    l(angle, "Value", sin, "A")
    rx, rz = n("Multiply", 1040, 160, B=radius), n("Multiply", 1040, 300, B=radius)
    l(cos, "Value", rx, "A")
    l(sin, "Value", rz, "A")
    px, pz = n("Add", 1300, 160, B=centre), n("Add", 1300, 300, B=centre)
    l(rx, "Value", px, "A")
    l(rz, "Value", pz, "A")
    world = n("MakeVec3", 1560, 200, Y=50)
    l(px, "Value", world, "X")
    l(pz, "Value", world, "Z")
    origin = n("World.GetOrigin", 1560, 330)
    position = n("SubtractVec3", 1820, 260)
    l(world, "Value", position, "A")
    l(origin, "Value", position, "B")
    move = n("SetPosition", 1820, 0)
    l(set_t, "Then", move, "In")
    l(position, "Value", move, "Vector")
    # Facing along the circle: the tangent (-sin, cos); a camera looks down -Z, so yaw = atan2(sin, -cos).
    negcos = n("Negate", 1040, 440)
    l(cos, "Value", negcos, "A")
    yaw = n("Atan2", 1300, 440)
    l(sin, "Value", yaw, "Y")
    l(negcos, "Value", yaw, "X")
    rotation = n("MakeVec3", 1560, 440, X=-0.3)
    l(yaw, "Value", rotation, "Y")
    turn = n("SetRotation", 2080, 0)
    l(move, "Then", turn, "In")
    l(rotation, "Value", turn, "Vector")
    inside = n("World.IsCellLoaded", 1820, 440)
    l(position, "Value", inside, "Position")
    set_in = n("Set.Bool", 2340, 0, Name="UnderCellLoaded")
    l(turn, "Then", set_in, "In")
    l(inside, "Value", set_in, "Value")
    for event, var, y in (("Event.WorldCellLoaded", "Loaded", 700), ("Event.WorldCellUnloaded", "Unloaded", 900),
                          ("Event.WorldOriginShifted", "Rebases", 1100)):
        e = n(event, 0, y)
        get = n("Get.Number", 260, y + 120, Name=var)
        inc = n("Add", 520, y + 120, B=1)
        l(get, "Value", inc, "A")
        st = n("Set.Number", 780, y, Name=var)
        l(e, "Then", st, "In")
        l(inc, "Value", st, "Value")
    return {"Format": "Zamin.VisualGraph", "Version": 10, "Nodes": nodes, "Links": links,
            "Variables": {"T": {"Type": "Number", "Default": 0}, "Loaded": {"Type": "Number", "Default": 0},
                          "Unloaded": {"Type": "Number", "Default": 0}, "Rebases": {"Type": "Number", "Default": 0},
                          "UnderCellLoaded": {"Type": "Bool", "Default": False}}}


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--size", type=int, default=8, help="cells per side (default 8; 32 for the large world)")
    ap.add_argument("--props", type=int, default=32, help="props per cell (default 32)")
    ap.add_argument("--out", default=os.path.join(ROOT, "Projects"), help="the folder WorldScale/ is written into")
    ap.add_argument("--origin", type=float, default=0.0,
                    help="world X / Z of cell (0, 0) in metres (default 0; e.g. 50000: a world 50 km out - the floating origin's test)")
    args = ap.parse_args()
    n = max(2, min(args.size, 63))
    project = os.path.join(args.out, "WorldScale")
    assets = os.path.join(project, "Assets")
    cells = []
    for cz in range(n):
        for cx in range(n):
            rng = random.Random(cx * 7919 + cz * 104729 + 17)
            path = "Scenes/Cells/Cell_%d_%d.zscene" % (cx, cz)
            write(os.path.join(assets, path), compact(cell_scene(cx, cz, args.props, rng)))
            cells.append({"ID": "%016x" % (1 + cz * n + cx), "Coordinate": [cx, 0, cz], "Layer": "main", "Scene": path,
                          "CPUBytes": 393216, "GPUBytes": 262144, "Dependencies": []})
    for cz in range(0, n, 8):
        for cx in range(0, n, 8):
            path = "Scenes/Landmarks/Waystone_%d_%d.zscene" % (cx, cz)
            write(os.path.join(assets, path), compact(landmark_scene(cx, cz)))
            cells.append({"ID": "%016x" % (0x10000 + cz * n + cx), "Coordinate": [cx, 0, cz], "Layer": "landmarks", "Scene": path,
                          "CPUBytes": 16384, "GPUBytes": 4096, "Dependencies": []})
    policy = {"LoadRadius": 160, "UnloadRadius": 208, "MainThreadMilliseconds": 3, "AxisMask": 5, "Layers": ["main"],
              "MaxResidentCells": 72, "MaxResidentEntities": 200000, "MaxEntitiesPerCell": 4096, "MaxBuildingCells": 1,
              "MaxActivationsPerFrame": 1, "MaxUnloadsPerFrame": 2, "MaxResolveEntitiesPerFrame": 48,
              "DeclaredCPUBytes": 24 * 1048576, "DeclaredGPUBytes": 16 * 1048576,
              "ViewDirectionWeight": 1.5, "AlwaysLoadedLayers": ["landmarks"], "PersistCellState": True, "MeasuredBudgets": True,
              "MaxSources": 16,
              # HLOD proxies for the cells not loaded out to 640 m (baked by the editor / ZaminBench --world --bake-hlod,
              # not committed) and the floating origin every 1024 m (docs/Terrain.md).
              "HLODDistance": 640, "HLODFadeSeconds": 0.3, "HLODMaxResidentBytes": 64 * 1048576, "HLODMaxUploadsPerFrame": 4,
              "HLODMaxTriangles": 1536, "HLODClusterSize": 8, "FloatingOriginDistance": 1024}
    o = args.origin
    world = {"Format": "ZaminWorld", "Version": 3, "Name": "WorldScale", "Origin": [o, -64, o], "CellSize": [CELL, 256, CELL],
             "Cells": cells, "Streaming": policy}
    write(os.path.join(assets, "Worlds/Main.zworld"), json.dumps(world, indent=1) + "\n")
    centre = o + n * CELL / 2
    write(os.path.join(assets, "Scripts/Flythrough.zgraph"), json.dumps(flythrough_graph(centre, (centre - o) * 0.6, 40.0), indent=1) + "\n")
    anchor = {"Scene": "Anchor", "Version": 5, "Entities": [
        {"Entity": 1001, "Tag": "Flythrough camera",
         "Transform": {"Translation": [centre, height(centre - o, centre - o) + 40, centre], "Rotation": [-0.35, 0, 0], "Scale": [1, 1, 1]},
         "Camera": {"ProjectionType": 0, "Primary": True, "PerspectiveFOV": 1.0, "PerspectiveNear": 0.1, "PerspectiveFar": 1000,
                    "ClearColor": [0.5, 0.66, 0.85, 1]},
         "StreamingSource": {"Enabled": True, "RadiusScale": 1, "Weight": 1, "UseViewDirection": True},
         "NativeScript": {"Class": "Zamin.VisualGraph", "Enabled": True, "Fields": {"Graph": {"Type": "String", "Value": "Scripts/Flythrough.zgraph"}}}},
        {"Entity": 1002, "Tag": "Sun", "Transform": {"Translation": [0, 0, 0], "Rotation": [-0.85, 0.6, 0], "Scale": [1, 1, 1]},
         "DirectionalLight": {"Color": [1, 0.96, 0.88], "Intensity": 2.4, "CastShadows": True}}]}
    write(os.path.join(assets, "Scenes/Anchor.zscene"), json.dumps(anchor, indent=1) + "\n")
    proj = {"Version": 2, "Project": {"Name": "WorldScale", "StartScene": "Scenes/Anchor.zscene", "StreamingWorld": "Worlds/Main.zworld",
                                      "AssetDirectory": "Assets", "Description": "World partition v2: a large streamed 3D world (generated: Tools/samples/gen_world_scale.py).",
                                      "Thumbnail": "Thumbnail.jpg"},
            "Player": {"Product": "WorldScale", "Width": 1280, "Height": 720, "VSync": True},
            "BuildScenes": [{"Path": "Scenes/Anchor.zscene", "Enabled": True}], "Export": {"ExcludeUnusedAssets": True}}
    write(os.path.join(project, "WorldScale.zproject"), json.dumps(proj, indent=2) + "\n")
    entities = len(cells) - len([c for c in cells if c["Layer"] == "landmarks"])
    print("WorldScale: %d x %d cells (+%d landmarks), %d entities -> %s" % (n, n, len(cells) - n * n,
                                                                          entities * (2 + args.props) + len(cells) - n * n, project))


if __name__ == "__main__":
    main()
