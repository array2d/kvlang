from geometry import *
from anatomy import rotation

azure=material("Summer blue","125eea",.31,.27,.34,Coat_Weight=.35)
lapis=material("Ultramarine","111c84",.26,.29,.22,Coat_Weight=.48)
aqua=material("Sky blue","39bdff",.32,.16,.65)
moonfeather=material("Snow","fff3d8",.31,.08,.69)
sunfeather=material("Sunlit edge","ffd274",.26,.34,2.36)
black=material("Sloe","080d2a",.18,.20,0,Coat_Weight=.6)

def iridescence(surface,edge):
    tree=surface.node_tree
    shader=tree.nodes['Principled BSDF']
    velvet=tree.nodes.new("ShaderNodeLayerWeight")
    sheen=tree.nodes.new("ShaderNodeValToRGB")
    sheen.color_ramp.elements[0].color=surface.diffuse_color
    sheen.color_ramp.elements[1].color=rgba(edge)
    sheen.color_ramp.elements[0].position=.24
    tree.links.new(velvet.outputs["Facing"],sheen.inputs[0])
    tree.links.new(sheen.outputs[0],shader.inputs["Base Color"])
    tree.links.new(sheen.outputs[0],shader.inputs["Emission Color"])

iridescence(azure,"41bbff")
iridescence(lapis,"407de4")

def wing_feather(parent,side,material,root,middle,tip,width,edge):
    t=np.linspace(0,1,19)[:,None]
    u=np.linspace(-1,1,7)[None,:]
    center=(1-t)**2*np.asarray(root)+2*t*(1-t)*np.asarray(middle)+t**2*np.asarray(tip)
    along=np.gradient(center,axis=0)
    across=unit(xyz(along[:,1],-along[:,0],.0))
    breadth=width*(.54+.61*np.sin(t*pi))*(1.-t**4)
    bend=.0034*(1-u*u)*np.sin(pi*t)
    scale=np.array([side,1.,1.])
    points=(center[:,None]+(u*breadth)[...,None]*across[:,None]+xyz(0.,0.,bend))*scale
    grid("Vane",parent,material,points,False,side<0)
    if edge:
        paths=[points[:,0],points[:,-1]]
        arc("Gilded edge",parent,sunfeather,paths,.00058,1)
    spine=points[:,3].copy()
    spine[:,2]+=.00036
    arc("Rachis",parent,aqua,[spine],.00046,1)

def pinion(root,side):
    arm=place("Pinion",root,position=(.019*side,-.018,.008))
    u=np.linspace(0.,1.,36)[:,None]
    angle=circle(26)[None,:]
    x=.189*u
    y=.0007+.111*u**2.53+(.034+.009*np.sin(u*pi))*(1.-u**2.4)*np.cos(angle)
    z=.021*np.sin(pi*u)-.013*u**2+.009*np.sin(angle)*(1.-u**2)
    points=xyz(x*side,y,z)
    grid("Leading edge",arm,azure,points,True,side<0)
    arc("Wing gold",arm,sunfeather,[points[:,13]],.00136)
    for index in range(14):
        portion=index/13
        length=.064+.094*portion**1.18
        lateral=.006+.192*portion
        root=(.006+.13*portion,.034*portion,.003+.009*portion)
        middle=(lateral-.008,.069+.019*portion,.014+.002*portion)
        tip=(lateral,length,-.023+.025*np.sin(portion*4))
        wing_feather(arm,side,[lapis,azure,lapis,aqua,azure][index%5],root,middle,tip,.0117,index in (1,5,9,13))
    for index in range(7):
        portion=index/7
        wing_feather(arm,side,azure,(.023*index,0,.008),(.023*index+.012,.046,.021),
                     (.023*index+.024,.055+.043*portion,.012),.0149,False)
    return arm

def leg(root,side):
    limb=place("Foot",root)
    for toe in (-1,0,1):
        offset=toe*.0039
        sweep("Toe",limb,antique,[(0.,0.,.0004,1.),(offset,-.003,.001,.89),(offset*1.33,-.008,.0002,.70),
                                (offset*1.56,-.0087,-.002,.093)],.00118)
    sweep("Heel",limb,antique,[(0.,-.001,0.,1.),(0.,.005,.0,.77),(0.,.007,-.0017,.093)],.00132)
    shin=arc("Ankle",root,antique,[np.zeros((13,3))],.00182)
    return limb,shin.data.splines[0]

def plumage(root):
    profile=smooth_path([(.009,-.061,.023,.009),(.019,-.052,.020,.018),(.025,-.045,.017,.026),(.033,-.028,.003,.030),
                         (.033,.003,.0,.032),(.024,.047,.0,.021),(.011,.081,-.004,.011),(.003,.105,-.006,.001)],6)
    width,along,z,depth=profile.T[:,:,None]
    angle=circle(44)[None,:]
    grid("Royal coat",root,azure,xyz(width*np.cos(angle),along,z+depth*np.sin(angle)),True,True)
    lower=np.linspace(-pi+.25,-.25,32)[None,:]
    grid("Ivory breast",root,moonfeather,xyz(width*np.cos(lower)*1.06,along-.001,z+depth*np.sin(lower)*1.06),False,True)
    head=place("Swallow",root,position=(0,-.054,.026))
    jewel("Crown",head,azure,(0.,0.,0.),(.031,.034,.031),36)
    jewel("Throat",head,moonfeather,(0.,-.009,-.016),(.025,.025,.018),32)
    sweep("Beak",head,gold,[(0.,-.022,.001,1.),(0.,-.034,.003,.71),(0.,-.046,.001,.26),(0.,-.051,-.001,.024)],.0093)
    hinge=place("Beak hinge",head,position=(0.,-.022,-.005))
    sweep("Lower beak",hinge,gold,[(0.,0.,0.,1.),(0.,-.011,-.001,.77),(0.,-.025,.003,.04)],.0071)
    tail=place("Tail fan",root,position=(0.,.046,-.001))
    for tuft in range(-1,2):
        sweep("Tuft",head,azure,[(tuft*.006,-.004,.021,1.),(tuft*.009,.017,.031,.84),
              (tuft*.015,.036,.037-.005*abs(tuft),.44),(tuft*.020,.042,.043-.007*abs(tuft),.02)],.0062)
    eyes=[]
    for side in [-1,1]:
        sweep("Azure mask",head,lapis,[(.018*side,-.024,.0,.68),(.026*side,-.014,.001,1.14),
              (.026*side,.006,.002,.70),(.017*side,.035,.006,.05)],.0078)
        eye=place("Swallow eye",head,position=(side*.027,-.017,.0032))
        jewel("Eye ring",eye,aqua,(0.,0.,0.),.00867)
        jewel("Eye",eye,black,(side*.0014,-.001,.0),.00832)
        jewel("Catchlight",eye,glint,(side*.0062,-.0059,.0039),.00223)
        jewel("Reflection",eye,pearl,(side*.0083,-.002,-.0037),.00108)
        eyes.append(eye)
        sweep("Sun stripe",head,sunfeather,[(.019*side,-.021,.012,.45),(.028*side,.003,.014,1.),(.01*side,.038,.019,0.)],.00123)
        for index in range(3):
            level=.013-.004*index
            sweep("Face plumes",head,[aqua,lapis,azure][index],[(.026*side,-.005,level,.31),(.029*side,.008,level,.84),
                  (side*.021,.032,level+.003,.41),(side*.015,.042,level+.007,.0)],.0036)
        coverts(root,side)
        for index in range(4):
            wing_feather(tail,side,[lapis,azure,lapis,azure][index],(0.,0.,.0),(.009*index,.067,.002-.005*index),
                         (.008+.022*index,.070+.012*index**2,.014-.006*index),.0115,index==3)
    return head,eyes,hinge,tail

def coverts(root,side):
    along=np.linspace(0,1,22)[:,None]
    across=np.linspace(-1,1,11)[None,:]
    plume=along*(1.-along)
    edges=[]
    quills=[]
    for layer in range(3):
        for feather in range(6):
            level=feather/5
            width=.009*np.sqrt(4*plume)*(1.-along**5)
            distance=.028+.003*layer-.017*level**2
            x=distance+.029*plume-.012*along**2+.003*(1.-across**2)
            y=-.020+along*(.123-.024*layer-.02*level)
            z=-.006+.031*level+.002*layer+.016*plume-.011*along+.003*along**3
            surface=xyz(side*(x-level*width*across),y,z+width*across)
            grid("Wing coverts",root,(lapis,azure,azure)[layer],surface,False,side>0)
            edge=surface[:,0].copy()
            edge[:,0]+=.00038*side
            edges.append(np.column_stack((edge,4*plume)))
            midrib=surface[:,5].copy()
            midrib[:,0]+=.00035*side
            quills.append(np.column_stack((midrib,4*plume)))
    arc("Down",root,aqua,edges,.00043,1)
    arc("Feather lines",root,lapis,quills,.00037,1)

class Bluebird:
    def __init__(self,motion,route,fingers):
        hand=fingers.mean(axis=1)
        landing_offset=np.array([-.006,.002,.049])
        self.perch=fingers-hand[:,None]-landing_offset
        self.body=place("Azure messenger",None)
        self.head,self.eyes,self.beak,self.tail=plumage(self.body)
        self.legs=[leg(self.body,side) for side in (-1,1)]
        self.wings=[pinion(self.body,side) for side in [-1,1]]
        self.route=route
        start=route[:,5:6]
        end=route[:,6:7]
        self.path=route[:,:3]+xyz(motion[:,1],motion[:,2],0)
        self.path+=start*(hand+[-.045,-.045,.025]-self.path)
        self.path+=end*(hand+landing_offset-self.path)
        velocity=np.gradient(self.path,axis=0)*frame_rate
        heading=unit(velocity)
        blend=smooth_landing(end)
        heading=unit(heading*(1.-blend)+np.array([-.99,.15,.073])*blend)
        heading[:,2]=np.clip(heading[:,2],-.66,.69)
        self.yaw=np.unwrap(np.arctan2(heading[:,0],-heading[:,1]))
        self.pitch=-np.arcsin(heading[:,2])
        bend=np.gradient(self.yaw)*frame_rate
        self.bank=np.clip(np.arctan(bend*length(velocity)[:,0]/10.),-.71,.71)
        for curve in (self.yaw,self.pitch,self.bank):
            curve[:]=np.convolve(np.pad(curve,3,mode="edge"),np.array([1,3,6,8,6,3,1])/28.,mode='valid')
        self.rim=lamp("Sun beam","POINT","8bcaff",(0,0,0),0.,.13)

    def pose(self,frame):
        time=frame/frame_rate
        flap,birth,start,land,fold=self.route[frame,3:8]
        self.body.location=self.path[frame]
        self.body.scale=(float(birth),)*3
        self.body.rotation_euler=(self.pitch[frame]+.021*sin(time*24),self.bank[frame],self.yaw[frame])
        nod=np.exp(-((time-23.31)/.157)**2)
        song=self.route[frame,11]
        self.beak.rotation_euler.x=.50*song
        self.tail.rotation_euler=(.053*sin(9.3*time)+land*(.23+.15*sin(7.5*time)+.16*nod),0.,.11*sin(10.*time))
        self.head.rotation_euler=(.016*land+.12*sin(5*time)+.48*nod-.17*song,-.15*sin(6*time),.39*land+.14*cos(time*7))
        for eye in self.eyes:
            eye.scale[2]=1.-.986*np.exp(-((time-23.35)/.053)**2)
        repose=rotation(self.body.rotation_euler).T
        for index,(foot,ankle) in enumerate(self.legs):
            side=2*index-1
            base=np.array([side*.010,.01,-.016])
            end=np.array([side*.013,.026,-.033])
            goal=repose@self.perch[frame,1-index]
            tip=end+land**3*(goal-end)
            foot.location=tip
            foot.rotation_euler=(.23,0.,-.14*side)
            middle=.56*base+.44*tip+[0.,.007,-.002]
            path=smooth_path([base,middle,tip],6)
            ankle.points.foreach_set('co',np.column_stack((path,np.ones(len(path)))).astype(np.float32).ravel())
        for item,sign in zip(self.wings,[-1,1]):
            item.rotation_euler=(.15*sin(time*31.4)*(1-fold)+.15*fold,-sign*((1-fold)*flap-.066*fold),sign*(1.19*fold+.061*sin(time*31.4+.42)*(1-fold)))
            item.scale=(1.-fold*.56,1.-fold*.75,1.-fold*.46)
        self.rim.location=self.path[frame]+np.array([0,0,.069])
        self.rim.data.energy=(.46+.21*start)*birth

def smooth_landing(amount):
    value=np.minimum(1.,amount*1.33)
    return value*value*(3.-2.*value)
