from contextlib import contextmanager
import bpy
import numpy as np
from mathutils import Vector
from math import pi, tau, sin, cos, radians

from produce import frame_rate
positions = {}
scene = bpy.context.scene
collections = [scene.collection]

@contextmanager
def collection(name):
    layer = bpy.data.collections.new(name)
    collections[-1].children.link(layer)
    collections.append(layer)
    yield layer
    collections.pop()

def colour(value):
    return np.power(np.array(list(bytes.fromhex(value)), float) / 255.0, 2.2)

def rgba(value):
    return (*colour(value), 1.0)

def material(name, pigment, roughness=0.4, metal=0.0, light=0, **options):
    result = bpy.data.materials.new(name)
    result.use_nodes = True
    result.diffuse_color = rgba(pigment)
    shader = result.node_tree.nodes['Principled BSDF']
    shader.inputs['Base Color'].default_value = rgba(pigment)
    shader.inputs['Roughness'].default_value = roughness
    shader.inputs['Metallic'].default_value = metal
    if light:
        shader.inputs['Emission Color'].default_value = rgba(pigment)
        shader.inputs['Emission Strength'].default_value = light
    for key, value in options.items():
        shader.inputs[key.replace('_',' ')].default_value = value
    return result

def input_colour(surface, channel='Tint', lit=0):
    tree = surface.node_tree
    shader = tree.nodes['Principled BSDF']
    attribute = tree.nodes.new('ShaderNodeAttribute')
    attribute.attribute_name = channel
    tree.links.new(attribute.outputs['Color'], shader.inputs['Base Color'])
    if lit:
        tree.links.new(attribute.outputs['Color'], shader.inputs['Emission Color'])
        shader.inputs['Emission Strength'].default_value = lit

def tint(geometry, values, channel='Tint'):
    layer = geometry.data.attributes.new(channel, 'FLOAT_COLOR', 'POINT')
    set_tint(layer, values)
    return layer

def set_tint(layer, values):
    points = np.asarray(values, np.float32).reshape(-1,3)
    layer.data.foreach_set('color', np.column_stack((points, np.ones(len(points), np.float32))).ravel())

def place(name, parent, data=None, position=(0,0,0)):
    item = bpy.data.objects.new(name, data)
    collections[-1].objects.link(item)
    item.parent = parent
    item.location = position
    return item

def assign(data, surface):
    data.materials.append(surface)

def mesh(name, parent, surface, points, faces, smooth=True):
    geometry = bpy.data.meshes.new(name)
    geometry.from_pydata(np.asarray(points).reshape(-1,3).tolist(), [], faces)
    geometry.update()
    if smooth:
        geometry.polygons.foreach_set('use_smooth', np.ones(len(geometry.polygons), bool))
    assign(geometry, surface)
    return place(name, parent, geometry)

def grid_faces(rows, columns, closed=False, reverse=False):
    indices = np.arange(rows * columns).reshape(rows, columns)
    if closed:
        indices = np.column_stack((indices,indices[:,0]))
    quads = np.stack((indices[:-1,:-1], indices[:-1,1:], indices[1:,1:], indices[1:,:-1]),axis=2).reshape(-1,4)
    return (quads[:,::-1] if reverse else quads).tolist()

def grid(name, parent, surface, points, closed=False, reverse=False):
    return mesh(name, parent, surface, points, grid_faces(*points.shape[:2], closed, reverse))

def update(geometry, points):
    data = geometry.data
    positions[data] = np.array(points, dtype=np.float32, order="C").reshape(-1, 3)
    data.attributes["position"].data.foreach_set("vector", positions[data].ravel())
    data.update_tag()

def smooth_path(control, steps=8):
    control = np.asarray(control,float)
    knots = np.concatenate((control[:1], control, control[-1:]))
    left, start, end, right = knots[:-3], knots[1:-2], knots[2:-1], knots[3:]
    t = np.arange(steps).reshape((1,-1)+(1,)*(control.ndim-1))/steps
    curve = (start[:,None] + .5*t*((end-left)[:,None]+t*((2*left-5*start+4*end-right)[:,None]+t*(3*(start-end)+right-left)[:,None])))
    return np.concatenate((curve.reshape((-1,)+control.shape[1:]), control[-1:]))

def arc(name, parent, surface, paths, radius, depth=3, cyclic=False):
    data = bpy.data.curves.new(name,'CURVE')
    data.dimensions = '3D'
    data.bevel_depth = radius
    data.bevel_resolution = depth
    data.use_fill_caps = True
    for path in paths:
        path = np.asarray(path, np.float32)
        spline = data.splines.new('POLY')
        spline.use_cyclic_u = cyclic
        spline.points.add(len(path)-1)
        spline.points.foreach_set('co',np.column_stack((path[:,:3],np.ones(len(path),np.float32))).ravel())
        if path.shape[1] == 4:
            spline.points.foreach_set('radius',np.ascontiguousarray(path[:,3]))
    assign(data,surface)
    return place(name,parent,data)

def sweep(name, parent, surface, points, radius, steps=8, depth=3):
    return arc(name,parent,surface,[smooth_path(points,steps)],radius,depth)

def xyz(x,y,z):
    return np.stack(np.broadcast_arrays(x,y,z),axis=-1)

def polar(radius, angle, height, depth=1.):
    return xyz(radius*np.sin(angle), -radius*np.cos(angle)*depth, height)

def circle(count):
    return np.arange(count)*tau/count

def length(vector):
    return np.linalg.norm(vector,axis=-1,keepdims=True)

def unit(vector):
    return vector / np.maximum(length(vector),1e-12)

def spheres(name,parent,surface,positions,radii,resolution=12,smooth=True):
    longitude = circle(resolution)[None,:]
    latitude = np.linspace(-pi*.5, pi*.5,resolution//2+1)[:,None]
    shell = polar(np.cos(latitude),longitude,np.sin(latitude)).reshape(-1,3)
    centers = np.asarray(positions).reshape(-1,3)
    points = centers[:,None]+shell[None]*np.broadcast_to(np.asarray(radii),(len(centers),3))[:,None]
    faces = np.array(grid_faces(len(latitude),resolution,True))
    indices = (np.arange(len(centers))[:,None,None]*len(shell)+faces[None]).reshape(-1,4)
    return mesh(name,parent,surface,points,indices.tolist(),smooth)

def jewel(name,parent,surface,position,radii,resolution=24,smooth=True):
    result = spheres(name,parent,surface,[(0,0,0)],radii,resolution,smooth)
    result.location = position
    return result

def oval(name,parent,surface,rx,ry,z,radius,offset=0):
    angles = circle(96)
    return arc(name,parent,surface,[xyz(rx*np.sin(angles),offset-ry*np.cos(angles),z)],radius,cyclic=True)

def lathe(name,parent,surface,profile,steps=5,columns=80):
    rows = smooth_path(profile, steps)
    angle = circle(columns)[None,:]
    radius = rows[:,0,None]
    depth = rows[:,2,None] if rows.shape[1]>2 else radius
    return grid(name,parent,surface,xyz(radius*np.sin(angle),-depth*np.cos(angle),rows[:,1,None]),True)

def star(name,parent,surface,position,radius,points=5,ratio=.43):
    angles = circle(points*2)
    edge = np.where(np.arange(points*2)%2==0,radius,radius*ratio)
    vertices = xyz(edge*np.sin(angles),0,edge*np.cos(angles)).tolist() + [[0,-radius*.34,0],[0,radius*.34,0]]
    faces = [[(index+1)%(2*points),index,points*2] for index in range(points*2)]
    faces += [[b,a,c+1] for a,b,c in faces]
    result = mesh(name,parent,surface,vertices,faces,False)
    result.location = position
    return result

def look(geometry, target):
    geometry.rotation_euler = (Vector(target)-geometry.location).to_track_quat('-Z','Y').to_euler()

def lamp(name,kind,colour_name,position,power,size,target=None):
    source = bpy.data.lights.new(name,kind)
    source.color = colour(colour_name)
    source.energy = power
    if kind=='AREA':
        source.shape = 'DISK'
        source.size = size
    elif kind=='SUN':
        source.angle = size
    else:
        source.shadow_soft_size = size
    item = place(name,None,source,position)
    if target is not None:
        look(item,target)
    return item

gold = material("Royal gilt","ffc458",.21,.89)
antique = material("Honey gold","cb6824",.33,.92)
pearl = material("Moon pearl","fff2e9",.21,.23,Coat_Weight=.52)
sapphire = material("Sapphire","135ace",.16,.42,.12,Coat_Weight=.7)
glint = material("Starlight","ffe9ab",.22,.22,4.5)
