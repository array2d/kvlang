import sys
import argparse
from pathlib import Path
import bpy

sys.path.insert(0, str(Path(__file__).resolve().parent))
bpy.ops.wm.read_factory_settings(use_empty=True)
from mathutils import Vector
from geometry import scene, place, rgba, lamp, look, collection
from produce import frame_rate, read_tracks
from shutter import Shutter

arguments = argparse.ArgumentParser()
arguments.add_argument('output',type=Path)
arguments.add_argument('--width',type=int,default=1280)
arguments.add_argument('--height',type=int,default=540)
arguments.add_argument('--samples',type=int,default=12)
arguments.add_argument('--device',choices=['OPTIX','METAL','CPU'],default='OPTIX')
arguments.add_argument('--shutter',type=float,default=0.)
arguments.add_argument('--store',required=True)
mode = arguments.add_mutually_exclusive_group()
mode.add_argument('--blend', action='store_true')
mode.add_argument('--timeline', action='store_true')
arguments.add_argument('--water',type=Path)
arguments.add_argument('--portrait',type=Path)
arguments.add_argument('--start',type=int,default=0)
arguments.add_argument('--stop',type=int,default=1)
arguments.add_argument('--stride',type=int,default=1)
arguments.add_argument('--frames',type=int,nargs='+')
arguments.add_argument('--png',action='store_true')
options = arguments.parse_args(sys.argv[sys.argv.index('--')+1:])
if options.timeline and (not options.water or options.shutter or options.frames):
    arguments.error("--timeline requires --water and uses --start for its initial pose")
options.output.mkdir(parents=True,exist_ok=True)

scene.render.engine = 'CYCLES'
if options.device!='CPU':
    preferences = bpy.context.preferences.addons['cycles'].preferences
    preferences.compute_device_type = options.device
    preferences.refresh_devices()
    for device in preferences.devices:
        device.use = device.type==options.device
        if device.use:
            print(device.name,options.device,flush=True)
    assert any(device.use for device in preferences.devices)
    scene.cycles.device='GPU'
scene.cycles.samples = options.samples
scene.cycles.use_denoising = True
scene.cycles.max_bounces = 6
scene.cycles.diffuse_bounces = 2
scene.cycles.glossy_bounces = 3
scene.cycles.transmission_bounces = 5
scene.cycles.transparent_max_bounces = 8
scene.cycles.sample_clamp_indirect = 8.
scene.cycles.use_adaptive_sampling = True
scene.cycles.adaptive_threshold = .04
scene.render.use_persistent_data = True
scene.render.resolution_x, scene.render.resolution_y = options.width, options.height
scene.render.resolution_percentage = 100
scene.render.image_settings.file_format = 'PNG' if options.png else 'JPEG'
scene.render.image_settings.quality = 96
scene.render.fps = frame_rate
scene.view_settings.view_transform = 'AgX'
scene.view_settings.look = 'AgX - Medium High Contrast'
scene.world = bpy.data.worlds.new("Blue hour")
scene.world.use_nodes=True
sky = scene.world.node_tree.nodes["Background"]
sky.inputs['Color'].default_value=rgba("456095")
sky.inputs['Strength'].default_value=.27
camera = place("Lens",None,bpy.data.cameras.new("Lens"))
scene.camera=camera
camera.data.clip_start=.008
camera.data.clip_end=1500.
camera.data.sensor_fit='HORIZONTAL'

def frame_camera(position, target, width):
    camera.location = position
    look(camera,target)
    distance = (Vector(target)-camera.location).length
    camera.data.lens = distance*36/width
    camera.data.dof.focus_distance = distance

def halation():
    scene.use_nodes=True
    tree=scene.node_tree
    source=tree.nodes["Render Layers"].outputs['Image']
    for kind,power,scale,limit in [('FOG_GLOW',.53,.21,1.20),('BLOOM',.34,.72,1.55)]:
        halo=tree.nodes.new('CompositorNodeGlare')
        halo.quality='HIGH'
        halo.glare_type=kind
        halo.inputs['Threshold'].default_value=limit
        halo.inputs['Size'].default_value=scale
        halo.inputs['Strength'].default_value=power
        halo.inputs['Saturation'].default_value=1.1
        tree.links.new(source,halo.inputs[0])
        source=halo.outputs['Image']
    tree.links.new(source,tree.nodes['Composite'].inputs[0])

def film():
    import kingdom
    from pool import Ripples
    from andor import Andor
    with collection("Moon and mountains"):
        kingdom.sky()
        kingdom.landscape()
        illuminate=kingdom.illuminate()
        kingdom.atmosphere()
    with collection("Water terrace"):
        kingdom.terrace()
        water=Ripples(feet,options.water,cameras[:,10])
    from constellations import Fire, interval
    with collection("Festival of lights"):
        constellations=Fire(motion,feet,flight)
    with collection("Princess Andor") as cast:
        artist=Andor(motion, options.portrait)
        control=place("Move Andor",None)
        control.empty_display_type='CIRCLE'
        control.empty_display_size=.54
        for part in cast.all_objects:
            if part.parent is None and part!=control:
                part.parent=control
    lamp("Twilight","AREA","86a7ff",(-3.,-.8,6.),187.,6.,(0.,0.,.42))
    key=lamp("Palace","AREA","ffd3ac",(-1.6,-2.7,2.4),97.,1.65,(0,0,1.19))
    back=lamp("Stars","AREA","69a7ff",(-2.3,2.0,2.46),325.,1.55,(0,0,1.36))
    rim=lamp("Golden rim","AREA","ffbc53",(1.32,1.20,2.35),550.,.84,(0,0,1.3))
    halo=lamp("Flare","AREA","ffd183",(.02,.31,1.12),.0,.75,(0.,-.9,1.07))
    halo.data.shape="RECTANGLE"
    halo.data.size=1.1
    halo.data.size_y=.29
    lamp("Reflection","AREA","ffbe89",(-.18,-1.13,.10),5.,.56,(-.52,0,.13))
    lamp("Water rim","AREA","61b7ff",(-.96,-.11,.075),4.2,.19,(-.18,-.2,.09))
    lamp("Softbox","AREA","becfff",(.61,-1.55,1.93),27.,1.4,(0,0,1.27))
    lamp("Moonlight","SUN","7fa9ff",(-5.,9.,11.),.92,.13,(0,0,0))
    for item in scene.objects:
        if item.type=='LIGHT' and item.data.type=='AREA':
            item.visible_glossy=False
    floor_light=lamp("Floor gold","AREA","ffc05b",(-.388,-.196,.14),1.12,.32,(-.48,-.24,.12))
    floor_light.visible_glossy=False
    floor_light.data.shape='RECTANGLE'
    floor_light.data.size=.036
    floor_light.data.size_y=.195
    foot_glow=lamp("Lake blue","AREA","a1ddff",(-.89,-.176,.086),2.12,.27,(-.51,-.25,.12))
    foot_glow.visible_glossy=False
    foot_glow.data.shape='RECTANGLE'
    foot_glow.data.size=.026
    foot_glow.data.size_y=.078
    step=lamp("Moonlit step","AREA","76bfff",(-.54,-.074,.101),0.,.12,(-.24,-.16,.06))
    amber=lamp("Gilded step","AREA","ffcd86",(.012,-.36,.123),0.,.104,(-.24,-.16,.06))
    step.visible_glossy=False
    amber.visible_glossy=False
    camera.data.dof.use_dof=True
    camera.data.dof.aperture_fstop=1.85
    camera.data.dof.aperture_blades=9
    def pose(frame):
        line=motion[frame]
        illuminate(line[26])
        artist.pose(line,feet[frame],rings[frame])
        bpy.context.view_layer.update()
        water.pose(line)
        halo.location=(line[1],line[2]+.49,1.04)
        halo.data.energy=19.*line[28]
        row=cameras[frame]
        frame_camera(row[:3],row[3:6],row[6])
        constellations.pose(frame,line,artist.head.matrix_world @ Vector((0.,-.095,.008)))
        camera.data.dof.aperture_fstop=row[7]
        shot=int(row[10])
        light_vector=rim.location-artist.head.matrix_world.translation
        forward=artist.head.matrix_world.to_quaternion() @ Vector((0.,-1.,0.))
        incidence=max(.0,light_vector.normalized().dot(forward)+.06)
        wattage=174. if shot==4 else 513.
        rim.data.energy=wattage/(1.+wattage*.046*incidence/light_vector.length_squared)
        back.data.energy=170. if shot==4 else 336.
        opening=1.-interval(line[0],2.10,3.60)
        key.data.energy=(121. if shot in (0,3,6) else 89.)-32.*opening
        floor_light.data.energy=.182*opening
        foot_glow.data.energy=.189*opening
        step.data.energy=1.16 if shot==2 else 0.
        amber.data.energy=.74 if shot==2 else 0.
        scene.view_settings.exposure=[-.16,-.31,-.24,-.11,-.44,-.29,-.27][shot]-.12*opening
        camera.data.dof.focus_distance+=row[8]
        camera.rotation_euler.rotate_axis("Z",row[9])
    return pose

def camera_view():
    for area in bpy.context.screen.areas:
        if area.type == 'VIEW_3D':
            viewport = area.spaces.active
            viewport.region_3d.view_perspective = 'CAMERA'
            viewport.overlay.show_overlays = False
            viewport.shading.color_type = 'MATERIAL'


def export_frames(pose):
    halation()
    if options.blend:
        camera_view()
        scene.render.filepath = "//Starlight.png"
        scene.render.image_settings.file_format = "PNG"
        scene.cycles.samples = 128
    elif options.shutter:
        pose = Shutter(pose, cameras[:,10], options.shutter)
    for frame in options.frames or range(options.start, options.stop, options.stride):
        pose(frame)
        path = options.output / f"{frame:04}"
        if options.blend:
            bpy.ops.wm.save_as_mainfile(filepath=str(path.with_suffix(".blend")), compress=True)
        else:
            scene.render.filepath = str(path)
            bpy.ops.render.render(write_still=True)


def timeline(pose):
    camera_view()
    scene.frame_start = 0
    scene.frame_end = len(motion) - 1
    scene.sync_mode = 'FRAME_DROP'
    scene.render.filepath = str(options.output) + "/"
    scene.render.use_lock_interface = True
    for frame, shot in enumerate(cameras[:, 10]):
        if frame == 0 or shot != cameras[frame - 1, 10]:
            scene.timeline_markers.new(f"Shot {int(shot) + 1}", frame=frame)

    def seek(current, graph):
        if not 0 <= current.frame_current < len(motion):
            raise IndexError(current.frame_current)
        pose(current.frame_current)

    bpy.app.handlers.frame_change_pre.append(seek)
    scene.frame_set(options.start)


motion, feet, rings, cameras, flight = read_tracks(options.store)
if options.timeline:
    timeline(film())
else:
    export_frames(film())
