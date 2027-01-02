import bpy
import numpy as np
from geometry import scene, frame_rate, positions


class Shutter:
    def __init__(self, pose, shots, duration):
        scene.render.use_motion_blur = True
        scene.render.motion_blur_shutter = duration
        self.pose = pose
        self.shots = shots
        self.moving = []
        bpy.app.handlers.frame_change_pre.append(self.expose)

    def sample(self, frame):
        positions.clear()
        self.pose(frame)
        transforms = {obj: obj.matrix_basis.copy() for obj in scene.objects}
        return transforms, positions.copy(), scene.camera.data.lens

    def __call__(self, frame):
        previous = frame - int(frame > 0 and self.shots[frame - 1] == self.shots[frame])
        following = frame + int(frame + 1 < len(self.shots) and self.shots[frame + 1] == self.shots[frame])
        before, start, left = self.sample(previous)
        after, end, right = self.sample(following)
        center, points, middle = self.sample(frame)
        self.lens = (left, middle, right)
        self.moving = [(obj, (before[obj], base, after[obj])) for obj, base in center.items()
                       if (before[obj] != after[obj] or base != before[obj])
                       and (before[obj].translation - after[obj].translation).length < .65
                       and base.determinant() > 0.]
        for surface in points.keys() & start.keys() & end.keys():
            speed = (end[surface] - start[surface]) * (frame_rate / (following - previous))
            speed[(speed * speed).sum(axis=1) > 144.] = 0.
            attributes = surface.attributes
            velocity = attributes.get("velocity") or attributes.new("velocity", "FLOAT_VECTOR", "POINT")
            velocity.data.foreach_set("vector", speed.ravel())
            surface.update_tag()

    def expose(self, current, graph):
        delta = current.frame_current_final - 1.
        index = 0 if delta < 0 else 2
        weight = abs(delta)
        for obj, keys in self.moving:
            obj.matrix_basis = keys[1].lerp(keys[index], weight) if weight else keys[1]
        current.camera.data.lens = self.lens[1] + (self.lens[index] - self.lens[1]) * weight
