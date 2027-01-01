import bpy,importlib,sys,time
import numpy as np
from pathlib import Path
from mathutils import Vector,Euler
arguments=sys.argv[sys.argv.index('--')+1:]
folder=Path(arguments[0]).resolve()
folder.mkdir(parents=True,exist_ok=True)
bpy.ops.wm.read_factory_settings(use_empty=True)
scene=bpy.context.scene
scene.render.fps=48
scene.frame_end=64
first=26
sys.path.insert(0,str(Path(__file__).resolve().parents[3]))
read=importlib.import_module("tutorial.3d.test").read
feet=np.frombuffer(read(arguments[2],'/footsteps')[0],'d').reshape(-1,2,6)
def box(name,center,size,role):
    bpy.ops.mesh.primitive_cube_add(location=center,size=1)
    obj=bpy.context.object
    obj.name=name
    obj.dimensions=size
    bpy.ops.object.transform_apply(location=False,rotation=False,scale=True)
    mod=obj.modifiers.new(name,'FLUID')
    mod.fluid_type=role
    bpy.context.view_layer.update()
    return obj,mod
def toe(side,offset,dimensions):
    bpy.ops.mesh.primitive_uv_sphere_add(segments=32,ring_count=16)
    obj=bpy.context.object
    obj.name='Contact'
    obj.dimensions=dimensions
    bpy.ops.object.transform_apply(location=False,rotation=False,scale=True)
    for frame in range(1,scene.frame_end+1):
        x,y,z,pitch,yaw,impact=feet[first+frame-1,side]
        obj.rotation_euler=(pitch,0.,yaw)
        obj.location=Vector((x,y,z-.012))+obj.rotation_euler.to_matrix()@Vector(offset)
        obj.keyframe_insert(data_path='location',frame=frame)
        obj.keyframe_insert(data_path='rotation_euler',frame=frame)
    mod=obj.modifiers.new('Toe','FLUID')
    mod.fluid_type='EFFECTOR'
    bpy.context.view_layer.update()
    setting=mod.effector_settings
    setting.surface_distance=.002
    setting.subframes=3
for side in range(2):
    toe(side,(0,.052,.027),(.086,.132,.065))
    toe(side,(0,.158,.045),(.052,.058,.103))
landing=int(np.nonzero(feet[:,1,5])[0][0])
origin=feet[landing,1,:2]
for index in range(9):
    angle=np.pi*(.12+index*2/9)
    direction=np.array([np.cos(angle),np.sin(angle)])
    center=origin+direction*.058
    burst,source=box('Lift',(*center,.004),(.029,.032,.019),'FLOW')
    lift=source.flow_settings
    lift.flow_type='LIQUID'
    lift.flow_behavior='INFLOW'
    lift.surface_distance=0.
    lift.use_initial_velocity=True
    lift.velocity_coord=(*(direction*(.62+.19*np.cos(index*12.97))),1.48+.62*np.sin(index*8.44))
    for offset,active in [(-1,False),(0,True),(1,True),(2,False)]:
        lift.use_inflow=active
        lift.keyframe_insert(data_path='use_inflow',frame=1+landing-first+offset)
x,y=-.47,-.245
liquid,flow=box('Pool',(x,y,-.039),(.94,.76,.078),'FLOW')
surface=flow.flow_settings
surface.flow_type='LIQUID'
surface.flow_behavior='GEOMETRY'
surface.surface_distance=0.
surface.use_plane_init=False
water,fluid=box('Ripple',(x,y,.109),(.89,.7,.31),'DOMAIN')
domain=fluid.domain_settings
domain.domain_type='LIQUID'
bpy.context.view_layer.update()
domain.resolution_max=int(arguments[1])
domain.cache_type='ALL'
domain.cache_directory=str(folder)
domain.cache_frame_start=scene.frame_start
domain.cache_frame_end=scene.frame_end
domain.simulation_method='FLIP'
domain.flip_ratio=.969
domain.timesteps_min=2
domain.timesteps_max=8
domain.cfl_condition=1.56
domain.use_mesh=True
domain.mesh_scale=2
domain.mesh_particle_radius=1.82
domain.mesh_smoothen_pos=2
domain.mesh_smoothen_neg=2
scene.frame_set(1)

print('Baking',domain.resolution_max,flush=True)
before=time.time()
print(bpy.ops.fluid.bake_all(),time.time()-before,flush=True)
