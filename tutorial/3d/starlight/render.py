import sys
import importlib
import argparse
from pathlib import Path
import bpy

sys.path.insert(0, str(Path(__file__).resolve().parent))
bpy.ops.wm.read_factory_settings(use_empty=True)
from geometry import *
from portrait import portrait
from hairstyle import hairstyle
from regalia import crown, earrings
from costume import Gown

arguments = argparse.ArgumentParser()
arguments.add_argument('output',type=Path)
arguments.add_argument('--width',type=int,default=896)
arguments.add_argument('--height',type=int,default=896)
arguments.add_argument('--samples',type=int,default=12)
arguments.add_argument('--device',choices=['OPTIX','METAL','CPU'],default='OPTIX')
arguments.add_argument('--stage',default='portrait')
arguments.add_argument('--store')
arguments.add_argument('--water',type=Path)
arguments.add_argument('--angle',type=float,default=10.)
arguments.add_argument('--smile',type=float,default=.12)
arguments.add_argument('--lift',type=float,default=0.)
arguments.add_argument('--start',type=int,default=0)
arguments.add_argument('--stop',type=int,default=1)
arguments.add_argument('--stride',type=int,default=1)
arguments.add_argument('--frames',type=int,nargs='+')
arguments.add_argument('--png',action='store_true')
options = arguments.parse_args(sys.argv[sys.argv.index('--')+1:])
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

def studio():
    lamp('Skylight','AREA','ffe0bf',(-1.05,-1.7,2.65),82.,1.8,(0,0,1.34))
    lamp('Sky reflection','AREA','aacfff',(1.9,-1.1,1.8),44.,2.25,(0,0,1.1))
    lamp('Evening','AREA','ffad59',(.52,1.15,2.2),170.,.85,(0,0,1.3))
    lamp('Sky rim','AREA','86baff',(-1.1,.85,1.45),84.,.66,(0,0,1.25))
    lamp("Pool","AREA","ffc885",(-.25,-.76,.14),12.,.54,(-.48,0,.08))
    lamp('Eye light','AREA','ffdbbc',(.02,-1.2,1.52),5.,.48,(0,0,1.4))

def test_portrait():
    studio()
    head = place("Head",None,position=(0,0,1.38))
    gaze,smile = portrait(head)
    hairstyle(head)
    crown(head)
    earrings(head)
    gaze()
    smile(options.smile)
    head.rotation_euler = (radians(-options.lift),radians(-4.),radians(options.angle))
    jewel("Collar",None,pearl,(0,0,1.188),(.216,.118,.09))
    lathe("High silk collar",None,pearl,[(.076,1.20),(.056,1.28),(.052,1.31)])
    frame_camera((0,-1.,1.417),(0,-.04,1.411),.488)

def read_motion():
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
    data=importlib.import_module('tutorial.3d.test').read(options.store,'/choreography','/footsteps','/fabric','/cameras','/swallow')
    return tuple(np.frombuffer(raw,dtype='float64').reshape(shape) for raw,shape in zip(data,[(-1,32),(-1,2,6),(-1,12,4),(-1,11),(-1,11)]))

def test_skirt():
    studio()
    root=place("Dress",None)
    skirt=Gown(root)
    def pose(frame):
        skirt.pose(motion[frame],rings[frame])
        root.rotation_euler[2]=radians(options.angle)
        frame_camera((0,-2.8,.65),(0,0,.49),1.35)
    return pose

def test_dancer():
    from andor import Andor
    studio()
    artist=Andor(motion)
    def pose(frame):
        line=motion[frame].copy()
        artist.pose(line,feet[frame],rings[frame])
        x,y=line[1:3]
        if options.stage=='torso':
            frame_camera((x,y-1.6,1.36),(x,y,1.221),.85)
        elif options.stage=='shoe':
            frame_camera((x+.26,y-1.,.134),(x,y-.13,.124),.61)
        else:
            frame_camera((x+3*sin(radians(options.angle)),y-3*cos(radians(options.angle)),1.18),(x,y,.87),2.06*options.width/options.height)
    return pose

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

def test_film():
    import kingdom
    from pool import Ripples
    from andor import Andor
    halation()
    kingdom.sky()
    kingdom.landscape()
    kingdom.terrace()
    kingdom.atmosphere()
    water=Ripples(feet,options.water)
    from constellations import Fire
    constellations=Fire(motion,feet,flight)
    artist=Andor(motion)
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
    floor_light=lamp("Floor gold","AREA","ffc05b",(-.28,-.017,.156),1.12,.32,(-.48,-.24,.12))
    floor_light.visible_glossy=False
    floor_light.data.shape='RECTANGLE'
    floor_light.data.size=.036
    floor_light.data.size_y=.195
    foot_glow=lamp("Lake blue","AREA","a1ddff",(-.89,-.176,.086),2.12,.27,(-.51,-.25,.12))
    foot_glow.visible_glossy=False
    foot_glow.data.shape='RECTANGLE'
    foot_glow.data.size=.026
    foot_glow.data.size_y=.078
    camera.data.dof.use_dof=True
    camera.data.dof.aperture_fstop=1.85
    camera.data.dof.aperture_blades=9
    def pose(frame):
        line=motion[frame]
        artist.pose(line,feet[frame],rings[frame])
        bpy.context.view_layer.update()
        water.pose(line)
        halo.location=(line[1],line[2]+.49,1.04)
        halo.data.energy=19.*line[28]
        constellations.pose(frame,line)
        x,y=line[1:3]
        if options.stage=='cinema':
            row=cameras[frame]
            frame_camera(row[:3],row[3:6],row[6])
            camera.data.dof.aperture_fstop=row[7]
            shot=int(row[10])
            light_vector=rim.location-artist.head.matrix_world.translation
            forward=artist.head.matrix_world.to_quaternion() @ Vector((0.,-1.,0.))
            incidence=max(.0,light_vector.normalized().dot(forward)+.06)
            wattage=174. if shot==5 else 513.
            rim.data.energy=wattage/(1.+wattage*.046*incidence/light_vector.length_squared)
            back.data.energy=170. if shot==5 else 336.
            key.data.energy=121. if shot in (1,4,7) else 89.
            floor_light.data.energy=.018 if shot==0 else 0.
            foot_glow.data.energy=.014 if shot==0 else 0.
            scene.view_settings.exposure=[-.28,-.16,-.31,-.24,-.11,-.44,-.29,-.27][shot]
            camera.data.dof.focus_distance+=row[8]
            camera.rotation_euler.rotate_axis("Z",row[9])
        elif options.stage=='lake':
            frame_camera((x+.33,-1.30,.063),(x+.085,-.21,.057),.76)
        elif options.stage=='medium':
            frame_camera((x+.25,y-1.85,1.25),(x,y,1.26),1.55)
        elif options.stage=='circle':
            frame_camera((x,y-1.69,4.03),(x,y,.91),3.74)
        else:
            frame_camera((x+.38,-3.82,.666),(x,y,.852),4.95)
    return pose

if options.stage=="portrait":
    test_portrait()
    animate=None
else:
    motion,feet,rings,cameras,flight=read_motion()
    tests={'skirt':test_skirt,'torso':test_dancer,'shoe':test_dancer,'dancer':test_dancer}
    animate=tests.get(options.stage,test_film)()
for frame in options.frames or range(options.start,options.stop,options.stride):
    if animate:
        animate(frame)
    scene.render.filepath=str(options.output / f"{frame:04}")
    bpy.ops.render.render(write_still=True)
