import argparse
import sys
from pathlib import Path

import bpy
import numpy as np
from mathutils.bvhtree import BVHTree

sys.path.insert(0, str(Path(__file__).resolve().parent))
bpy.ops.wm.read_factory_settings(use_empty=True)

from anatomy import fingertips
from andor import Andor
from bluebird import Bluebird
from geometry import collection
from produce import frame_rate, read_tracks


def solids(parts, names=()):
    return [part for part in parts if part.type in {"MESH", "CURVE"}
            and (not names or part.name.partition(".")[0] in names)]


def bounds(parts):
    matrices = np.array([part.matrix_world for part in parts])
    corners = np.asarray([part.bound_box for part in parts])[:, [0, 6]]
    centers = (corners[:, 0] + corners[:, 1]) * .5
    radii = (corners[:, 1] - corners[:, 0]) * .5
    linear = matrices[:, :3, :3]
    world = np.einsum("nij,nj->ni", linear, centers) + matrices[:, :3, 3]
    half = np.einsum("nij,nj->ni", np.abs(linear), radii)
    return world - half, world + half


def candidates(left, right):
    bottom, top = bounds(left)
    lower, upper = bounds(right)
    indices = np.flatnonzero(((bottom < upper.max(axis=0)) & (top > lower.min(axis=0))).all(axis=1))
    rows, columns = np.where(((bottom[indices, None] < upper) & (top[indices, None] > lower)).all(axis=2))
    return [(left[row], right[column]) for row, column in zip(indices[rows], columns)]


def surface(part, graph):
    evaluated = part.evaluated_get(graph)
    mesh = evaluated.to_mesh()
    mesh.transform(part.matrix_world)
    points = np.empty((len(mesh.vertices), 3), np.float32)
    indices = np.empty((len(mesh.loop_triangles), 3), np.int32)
    mesh.vertices.foreach_get("co", points.ravel())
    mesh.loop_triangles.foreach_get("vertices", indices.ravel())
    evaluated.to_mesh_clear()
    return BVHTree.FromPolygons(points.tolist(), indices.tolist(), all_triangles=True)


def check(store, portrait):
    motion, feet, fabric, _, flight = read_tracks(store)
    with collection("Princess") as cast:
        artist = Andor(motion, portrait)
    body = solids(cast.all_objects)
    bird = Bluebird(motion, flight, np.stack([fingertips(row, 1) for row in motion]))
    plumage = solids(bird.body.children_recursive)
    arms = solids(body, {"Puffed silk sleeve", "Sleeve cap", "Elbow", "Palm", "Lace cuff"})
    hair = solids(body, {"Curls", "Streamers"})
    hands = [solids(arm.upper.children_recursive, {"Palm", "Thumb", "Finger", "Fingertip", "Puffed silk sleeve"})
             for arm in artist.arms]
    legs = [[leg] + solids(shoe.children_recursive) for leg, shoe in zip(artist.legs, artist.shoes)]
    dress = solids(body, {"Petticoat", "Night sky", "Wild rose", "Brocade sash"})
    limbs = list(dict.fromkeys(arms + hands[0] + hands[1] + legs[0] + legs[1]))
    graph = bpy.context.evaluated_depsgraph_get()
    contact_frames = 0
    for frame, row in enumerate(motion):
        artist.pose(row, feet[frame], fabric[frame])
        bird.pose(frame)
        bpy.context.view_layer.update()
        pairs = candidates(arms, hair) + candidates(*hands) + candidates(*legs)
        pairs += candidates(limbs, dress)
        if flight[frame, 4] > 0.:
            pairs += candidates(body, plumage)
        triangles = {part: surface(part, graph) for part in {item for pair in pairs for item in pair}}
        hits = {(left.name.partition(".")[0], right.name.partition(".")[0])
                for left, right in pairs if triangles[left].overlap(triangles[right])}
        allowed = {("Fingertip", "Heel")} if flight[frame, 6] > .99 else set()
        assert hits == allowed, (frame, hits)
        contact_frames += bool(hits)
        if frame % frame_rate == 0:
            print("checked frame", frame, flush=True)
    assert contact_frames > 0
    print(f"{len(motion)} frames, {contact_frames} fingertip contacts")


parser = argparse.ArgumentParser()
parser.add_argument("store")
parser.add_argument("--portrait", type=Path)
check(**vars(parser.parse_args(sys.argv[sys.argv.index("--") + 1:])))
