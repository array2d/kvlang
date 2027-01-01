from costume import *
from regalia import filigree
from mathutils import Euler

def swallow(parent):
    clasp=place("Blue swallow",parent,position=(0,-.132,.251))
    clasp.rotation_euler=(.06,-.24,.04)
    for side in [-1,1]:
        sweep("Tail",clasp,gold,[(-.006,0,0,1.),(-.022,0,.004*side,.6),(-.042,0,.014*side,.05)],.0048)
        sweep("Tail",clasp,sapphire,[(-.006,-.002,0,1.),(-.022,-.002,.004*side,.6),(-.042,-.002,.014*side,.05)],.0038)
        outline=[(-.005,.0,.003,1.),(-.011,.0,.014,1.35),(-.030,.0,.023,.7),(-.052,.0,.026,.05)]
        wing=place("Open wing",clasp)
        wing.rotation_euler[1]=.55*side
        sweep("Rim",wing,gold,outline,.0062)
        sweep("Feathers",wing,sapphire,[(x,-.002,z,width) for x,y,z,width in outline],.0052)
    jewel("Gold setting",clasp,gold,(.008,0,0),(.024,.008,.0098))
    jewel("Swallow breast",clasp,sapphire,(.007,-.004,.002),(.023,.008,.0077))
    jewel("Bird",clasp,sapphire,(.028,-.002,.008),.0088)
    jewel("Eye",clasp,glint,(.03,-.010,.009),.0017)
    sweep("Beak",clasp,gold,[(.031,0,.009,1),(.049,-.002,.01,.006)],.004)

def bow(parent):
    knot=place("Silk bow",parent,position=(0,-.128,.008))
    for side in [-1,1]:
        u=np.linspace(0,1,25)[:,None]
        a=circle(44)[None,:]
        x=side*(.011+.092*u+.008*np.cos(a+.85)*u)
        y=-.02*np.cos(a)*(.20+.8*u)+.013*np.sin(u*pi)+.006*np.sin(3*a)*u+.014*u
        z=.014*u+(.012+.032*u)*np.sin(a)
        grid("Bow loop",knot,berry,xyz(x,y,z),True,side>0)
        arc("Gilt edge",knot,thread,[xyz(x,y,z)[-1]],.0016,cyclic=True)
        sweep("Bow pleat",knot,thread,[(side*.01,-.004,0,.8),(side*.04,.004,.009,.47),(side*.095,-.007,.027,.05)],.0018)
    jewel("Knot",knot,berry,(0,0,0),(.024,.022,.027))
    for side in [-1,1]:
        angle=circle(32)
        arc("Clasp",knot,gold,[xyz(side*.013,-.019*np.cos(angle),.024*np.sin(angle))],.0024,cyclic=True)

def mantle(parent):
    a=circle(192)[None,:]
    u=np.linspace(0,1,28)[:,None]
    ruffle=(.5-.5*np.cos(16*a))**.63
    for level,surface in enumerate([blossom,ivory]):
        extent=.21-.019*level+.011*ruffle
        radius=.048+(extent-.048)*u
        height=.331-.064*u-.044*u**2+.017*level-.017*u**3*ruffle
        height+=.0045*u*np.cos(16*a)
        points=xyz(radius*np.sin(a),-(.052+.080*u)*np.cos(a),height+.019*u*np.cos(a))
        grid("Scalloped capelet",parent,surface,points,True,True)
        arc("Mantle gold",parent,thread,[points[-1]],.0026,cyclic=True)
        arc("Braided trim",parent,thread,[points[-5]],.00094,cyclic=True)
        beads=points[-3,::3].copy()
        beads[:,2]+=.002
        spheres("Pearl edging",parent,pearl,beads,.0024,10)
    for i in [-3,-2,-1,1,2,3]:
        a=i*pi/8
        detail=filigree(parent,thread,(.194*sin(a),-.133*cos(a),.245+.017*cos(a)),.029)
        detail.rotation_euler=(.40,0,a*.88)

def bodice(parent):
    lathe("Fitted jacket",parent,ivory,[(.117,-.012,.108),(.101,.041,.090),(.105,.09,.093),(.129,.167,.104),(.149,.215,.101),(.152,.254,.089),(.062,.301,.061)])
    lathe("Silk sash",parent,berry,[(.125,-.015,.114),(.122,.0,.113),(.109,.025,.103)])
    oval("Sash border",parent,thread,.109,.103,.025,.0018)
    lathe("Collar",parent,ivory,[(.071,.273),(.056,.32),(.049,.367)])
    u=np.linspace(0,1,13)[:,None]
    a=circle(132)[None,:]
    radius=.061+.012*u+.007*u*np.cos(25*a)
    position=polar(radius,a,.298+u*(.056+.008*np.sin(a*25))-.01*np.cos(a))
    grid("Lace collar",parent,chiffon,position,True)
    arc("Lace edge",parent,pearl,[position[-1]],.0017,cyclic=True)
    for side in [-1,1]:
        for sign in [-1,1]:
            seam=place("Bodice panel",parent)
            seam.rotation_euler[2]=0 if sign==1 else pi
            sweep("Leaf",seam,gold,[(.041*side,-.100,.018),(.057*side,-.083,.075),(.080*side,-.084,.175),(.098*side,-.084,.225)],.0021)
            sweep("Piping",seam,thread,[(.019*side,-.105,.0),(.025*side,-.091,.073),(.028*side,-.103,.167),(.029*side,-.102,.220)],.0017)
            ornament=filigree(seam,thread,(side*.036,-.094,.071),.081,.39*side)
            ornament.rotation_euler[2]=.43*side
            filigree(seam,thread,(side*.057,-.098,.154),.059,.31*side)
    for sign in [-1,1]:
        for index in range(6):
            z=.055+.031*index
            y=sign*(.090+.016*min(index/3.,1))
            jewel("Button socket",parent,gold,(0,y,z),(.0098,.006,.0098),16)
            jewel("Pearl button",parent,pearl,(0,y+sign*.004,z),.0076,16)
    mantle(parent)
    swallow(parent)
    bow(parent)

def sleeve(parent,length,width):
    u=np.linspace(0,1,42)[:,None]
    a=circle(64)[None,:]
    folds=.076*np.cos(11*a+4*u)+.050*np.cos(7*a-5*u)+.034*np.sin(9*a+10*u)
    radius=(width*.41+width*.59*np.sin(pi*u**.78)**.62)*(1+folds)
    z=-length*u+.013*np.sin(7*a+u*4)*u*(1-u)
    grid("Puffed silk sleeve",parent,ivory,polar(radius,a,z),True,True)
    for i in range(8):
        angle=a[:,8*i]
        line=polar(radius[:,8*i]+.00065,angle,z[:,8*i])
        arc("Sheer ribbons",parent,chiffon,[line],.0016,1)

def hand(parent,side):
    wrist=place("Hand",parent,position=(0,0,-.208))
    lathe("Palm",wrist,skin,[(.011,-.084,.007),(.027,-.075,.012),(.030,-.050,.015),(.021,-.012,.017),(.022,.012,.017)],4,30)
    fingers=[]
    for index,size in enumerate([.057,.063,.057,.046]):
        x=side*(index-1.5)*.01335
        digit=place("Finger",wrist,position=(x,.0,-.069+.007*(index==3)))
        width=.0071-.00052*index
        end=side*(index-1.3)*.006
        sweep("Finger",digit,skin,[(0,0,.012,1.15),(0,0,0,1.),
                   (.52*end,-.004,-.44*size,.9),(.87*end,-.009,-.77*size,.80),(end,-.014,-size,.67)],width,4)
        jewel("Fingertip",digit,skin,(end,-.014,-size),width*.67,12)
        fingers.append(digit)
    sweep("Thumb",wrist,skin,[(-side*.014,0,-.022,1.31),(-side*.029,-.006,-.043,1.),
          (-side*.041,-.013,-.059,.81),(-side*.048,-.020,-.077,.64)],.0107,5)
    jewel("Thumb",wrist,skin,(-side*.048,-.020,-.077),.0069,12)
    return wrist,fingers

class Arm:
    def __init__(self,parent,side):
        self.side=side
        self.upper=place("Shoulder",parent,position=(side*.148,0,.24))
        self.lower=place("Elbow",self.upper,position=(0,0,-.229))
        jewel("Sleeve cap",self.upper,chiffon,(0,0,-.033),(.066,.068,.078))
        sleeve(self.upper,.242,.071)
        jewel("Elbow",self.upper,ivory,(0,0,-.226),.039,24)
        sleeve(self.lower,.185,.052)
        for i in [-1,1]:
            filigree(self.lower,gold,(0,-.051,-.103),.052,i*.41)
        lathe("Lace cuff",self.lower,chiffon,[(.035,-.227),(.025,-.217),(.026,-.174),(.035,-.163)])
        oval("Cuff stitching",self.lower,thread,.028,.028,-.216,.0017)
        oval("Cuff stitching",self.lower,thread,.027,.027,-.178,.0017)
        jewel("Cuff link",self.lower,gold,(0,-.026,-.198),.007)
        jewel("Cuff pearl",self.lower,pearl,(0,-.031,-.198),.0048)
        self.hand,self.fingers=hand(self.lower,side)

    def pose(self,motion):
        index=int(self.side>0)
        elevation=motion[14+index]
        swing=motion[16+index]
        extension=motion[18+index]
        curl=motion[20+index]
        self.upper.rotation_euler=(0,-self.side*(pi*.5+elevation),-self.side*swing)
        self.lower.rotation_euler=(-.36-.065*sin(motion[0]*3.1),-self.side*extension,0)
        self.hand.rotation_euler=(-curl*.47,self.side*(.18+.14*cos(motion[0]*4.08+index)),self.side*(.68+.24*motion[24]))
        for finger,digit in enumerate(self.fingers):
            digit.rotation_euler[0]=-curl*(.5+finger*.46)

def shoe(parent,side):
    slipper=place("Golden slipper",parent)
    heel=material("Pumps","ef9931",.26,.61)
    sole=material("Sole","914525",.46,.22)
    sections=smooth_path([(.00001,-.010,.030,.002),(.036,.006,.028,.023),(.042,.040,.028,.028),
                          (.036,.093,.043,.038),(.033,.139,.067,.043),(.033,.168,.069,.039),
                          (.025,.188,.067,.031),(.0001,.198,.066,.001)],6)
    a=circle(48)[None,:]
    width,y,height,depth=[part[:,None] for part in sections.T]
    grid("Satin pump",slipper,heel,xyz(width*np.cos(a),y,height+depth*np.sin(a)),True,True)
    jewel("Sole",slipper,sole,(0,.039,.005),(.039,.048,.005))
    jewel("Silk stocking",slipper,ivory,(0,.113,.080),(.032,.065,.043))
    support=lathe("Heel",slipper,heel,[(.013,0.),(.015,.012),(.018,.030),(.029,.049)],4,28)
    support.location[1]=.164
    for i in range(2):
        t=np.linspace(0,pi,32)
        band=xyz((.031+.003*i)*np.cos(t),.075+.034*i+.002*np.sin(t),.051+.006*i+(.064+.006*i)*np.sin(t))
        arc("Strap",slipper,heel,[band],.0068,3)
        jewel("Pearl clasp",slipper,pearl,(side*.031,.075+.034*i,.075+.015*i),.0086)
    sweep("Throat",slipper,gold,[(-.040,.047,.034),(-.026,.050,.052),(0,.052,.060),(.026,.050,.052),(.040,.047,.034)],.0018)
    filigree(slipper,gold,(0,.009,.052),.042).rotation_euler[0]=-1.00
    jewel("Dew",slipper,pearl,(0,.013,.059),.006)
    return slipper
