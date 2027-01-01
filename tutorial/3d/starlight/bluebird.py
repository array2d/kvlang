from geometry import *
from tresses import rotation

azure=material("Summer blue","125eea",.31,.27,.34,Coat_Weight=.35)
lapis=material("Ultramarine","111c84",.26,.29,.22,Coat_Weight=.48)
aqua=material("Sky blue","39bdff",.32,.16,.65)
moonfeather=material("Snow","fff3d8",.31,.08,.69)
sunfeather=material("Sunlit edge","ffd274",.26,.34,2.36)
black=material("Sloe","080d2a",.18,.20,0,Coat_Weight=.6)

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
    sweep("Beak",head,gold,[(0.,-.020,.0,1.),(0.,-.031,.001,.76),(0.,-.052,-.001,.022)],.0095)
    sweep("Lower beak",head,antique,[(0.,-.021,-.005,1.),(0.,-.033,-.006,.81),(0.,-.049,-.002,.022)],.0072)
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
        for index in range(4):
            distance=.031-index*.0037
            sweep("Scapulars",root,lapis if index%2 else azure,[(side*distance,-.016,.014,1.6),
                 (side*distance,.017,.012+.005*index,.99),(side*.013,.081,.012+.003*index,.0)],.0061)
        for index in range(4):
            wing_feather(root,side,[lapis,azure,lapis,azure][index],(0.,.045,.0),(.011*index,.11,.003),
                         (.008+.021*index,.116+.012*index**2,.013-.009*index),.0105,index==3)
    return head,eyes

class Bluebird:
    def __init__(self,motion,route,fingers):
        hand=fingers.mean(axis=1)
        landing_offset=np.array([-.006,.002,.049])
        self.perch=fingers-hand[:,None]-landing_offset
        self.body=place("Azure messenger",None)
        self.head,self.eyes=plumage(self.body)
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
        self.head.rotation_euler=(.016*land+.12*sin(5*time)+.37*nod,-.15*sin(6*time),.39*land+.14*cos(time*7))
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
            item.rotation_euler=(.15*sin(time*31.4)+.24*fold,-sign*((1-fold)*flap+.09*fold),sign*(.86*fold+.061*sin(time*31.4+.42)))
            item.scale=(1-fold*.58,1-fold*.62,1.)
        self.rim.location=self.path[frame]+np.array([0,0,.069])
        self.rim.data.energy=(.46+.21*start)*birth

def smooth_landing(amount):
    value=np.minimum(1.,amount*1.33)
    return value*value*(3.-2.*value)
