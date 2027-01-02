from wardrobe import *
from tresses import Tresses
from anatomy import skeleton, waist
from portrait import portrait
from hairstyle import hairband, hairstyle
from regalia import crown,earrings

def leg(parent):
    return grid("Stockings",parent,ivory,polar(.03,circle(24)[None,:],np.linspace(.1,.89,18)[:,None]),True)

def move_leg(item,hip,ankle,turn):
    span=length(hip-ankle).item()
    leg=(hip-ankle)/span
    facing=np.array([sin(turn),-cos(turn),.0])
    direction=unit(facing-leg*(leg@facing))
    knee=.5*(ankle+hip)+direction*np.sqrt(.416**2-.25*span**2)
    path=smooth_path([ankle,knee,hip],8)
    points=np.concatenate((path[:1]-[0,0,.042],path))
    radius=np.interp(np.linspace(0,1,18),[0,.12,.32,.49,.8,1.],[.026,.025,.042,.037,.059,.064])
    update(item,points[:,None]+polar(radius[:,None],circle(24)[None,:],0.))
    return points[[9,3]]

def anchor_neck(portrait,head):
    rest=head.parent.matrix_basis @ head.matrix_basis
    points=np.empty((len(portrait.data.vertices),3),np.float32)
    portrait.data.vertices.foreach_get("co",points.ravel())
    x,y,z=(points*np.asarray(rest.to_scale())+np.asarray(rest.translation)).T
    level=np.clip((.36-z+.38*y)/.041,0.,1.)
    level*=np.clip((.080-np.hypot(x,y))/.021,0.,1.)
    weight=np.rint(255*level**2*(3.-2.*level)).astype(np.uint8)
    binding=portrait.vertex_groups.new(name="Neckline")
    for step in np.unique(weight[weight>0]):
        binding.add(np.flatnonzero(weight==step).tolist(),float(step)/255.,"REPLACE")
    rest.translation.z-=.030
    anchor=portrait.modifiers.new("Neckline","HOOK")
    anchor.object=head.parent.parent
    anchor.matrix_inverse=rest
    anchor.vertex_group=binding.name

def performance(head, path):
    with bpy.data.libraries.load(str(path.resolve()), link=True) as (library, cast):
        cast.meshes = ["Portrait"]
    mesh, = cast.meshes
    portrait=place("Portrait",head,mesh)
    source = mesh.library
    mesh.make_local()
    for material in mesh.materials:
        material.make_local()
    for asset in source.users_id:
        asset.make_local()
    assert not source.users_id
    bpy.data.batch_remove(ids=[source])
    anchor_neck(portrait,head)
    shapes = mesh.shape_keys
    shapes.animation_data_clear()
    blink, horizontal, vertical, smile, wonder = [shapes.key_blocks[name] for name in
        ("Blink", "Look across", "Look up", "Smile", "Wonder")]

    def pose(line):
        opening, joy, across, up = line[10:14]
        blink.value = 1. - opening
        horizontal.value = across * 100. * min(1., opening)
        vertical.value = up * 200. * min(1., opening)
        smile.value = joy
        wonder.value = line[32]

    return pose

class Andor:
    def __init__(self,motion,source):
        self.dancer=place("Princess Andor",None)
        self.torso=place("Bodice",self.dancer,position=(0,0,.946))
        self.neck=place("Neck",self.torso,position=(0,0,.347))
        self.head=place("Head",self.neck,position=(0,-.014,.087))
        self.head.scale=(1.05,1.05,1.05)
        with collection("Portrait"):
            if source:
                self.expression=performance(self.head,source)
                hairband(self.head)
            else:
                self.expression=portrait(self.head)
                throat=lathe("Neck",self.head,skin,[(.047,-.165),(.036,-.116),(.040,-.053)])
                anchor_neck(throat,self.head)
                hairstyle(self.head)
        with collection("Golden braids and ribbons"):
            self.hair=Tresses(motion)
        with collection("Festival jewellery"):
            crown(self.head)
            self.earrings=earrings(self.head)
            if source:
                for side,drop in zip((-1,1), self.earrings):
                    drop.location=(.111*side,-.046,-.012)
        self.arms=[Arm(self.torso,side) for side in [-1,1]]
        self.shoes=[shoe(None,side) for side in [-1,1]]
        self.legs=[leg(None),leg(None)]
        bodice(self.torso)
        with collection("Gown of the city"):
            self.skirt=Gown(self.dancer)

    def pose(self,motion,feet,rings):
        self.hair.pose(round(motion[0]*frame_rate))
        self.dancer.location=motion[1:4]
        self.dancer.rotation_euler[2]=motion[4]
        self.torso.rotation_euler,self.neck.rotation_euler=skeleton(motion)
        self.torso.location[2]=waist(motion)
        self.expression(motion)
        for side,drop in enumerate(self.earrings):
            drop.rotation_euler=(motion[8]+.21*sin(motion[0]*5.+side),.28*motion[24]+.10*sin(motion[0]*7+side),0.)
        for arm in self.arms:
            arm.pose(motion)
        supports=[]
        for index,slipper in enumerate(self.shoes):
            toe=feet[index]
            slipper.location=toe[:3]-[0.,0.,.010]
            slipper.rotation_euler=(toe[3],0.,toe[4])
            ankle=Vector(toe[:3])+slipper.rotation_euler.to_matrix() @ Vector((0.,.141,.099))
            hip=Vector(motion[1:4])+self.dancer.rotation_euler.to_matrix() @ Vector(((2*index-1)*.081,0,.84))
            supports.extend(move_leg(self.legs[index],np.array(hip),np.array(ankle),motion[4]))
        self.skirt.pose(motion,rings,(np.array(supports)-motion[1:4])@np.asarray(self.dancer.rotation_euler.to_matrix()))
