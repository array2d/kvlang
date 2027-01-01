from costume import *
from regalia import filigree
from tresses import rotation,skeleton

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
    knot=place("Silk bow",parent,position=(0,-.143,.013))
    knot.scale=(1.18,1.26,1.53)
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

finger_lengths = (.057, .063, .057, .046)

def hand(parent,side):
    wrist=place("Hand",parent,position=(0,0,-.208))
    lathe("Palm",wrist,skin,[(.011,-.084,.007),(.027,-.075,.012),(.030,-.050,.015),(.021,-.012,.017),(.022,.012,.017)],4,30)
    fingers=[]
    for index,size in enumerate(finger_lengths):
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

def arm_angles(line,side):
    index=int(side>0)
    curl=line[20+index]
    perch=sin(pi*.5*min(1.,line[31]*1.58))**2*index
    opening=line[30]+.72*abs(line[24])
    shoulder=(0.,-side*(pi*.5+line[14+index]),-side*line[16+index])
    elbow=(-.36-.065*sin(line[0]*3.1),-side*line[18+index],0.)
    wrist=(-.47*curl,side*(.18+.14*cos(line[0]*4.08+index)),side*(.68+.24*line[24]+1.15*perch))
    fingers=[(-curl*(.5+i*.46)-perch*.035*i*i,-side*(i-1.32)*(.018+.059*opening)*(1.-perch),0.) for i in range(4)]
    return shoulder,elbow,wrist,fingers

def fingertips(line,side):
    torso,_=skeleton(line)
    shoulder=rotation((0.,0.,line[4]))@rotation(torso)
    swing,extension,flexion,fingers=arm_angles(line,side)
    upper=shoulder@rotation(swing)
    lower=upper@rotation(extension)
    hand=lower@rotation(flexion)
    wrist=(line[1:4]+[0.,0.,.946]+shoulder@[side*.148,0.,.24]+upper@[0.,0.,-.229]+lower@[0.,0.,-.208])
    return np.array([wrist+hand@([side*(i-1.5)*.01335,0.,-.069]+rotation(fingers[i])@[side*(i-1.3)*.006,-.014,-size])
                     + [0,0,(.0071-.00052*i)*.67+.00095] for i,size in enumerate(finger_lengths[:2])])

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
        self.upper.rotation_euler,self.lower.rotation_euler,self.hand.rotation_euler,angles=arm_angles(motion,self.side)
        for finger,orientation in zip(self.fingers,angles):
            finger.rotation_euler=orientation

def shoe(parent,side):
    slipper=place("Star slippers",parent)
    satin=silk("Marigold satin","e1984e",.16)
    shader=satin.node_tree.nodes['Principled BSDF']
    shader.inputs['Metallic'].default_value=.42
    shader.inputs['Roughness'].default_value=.29
    leather=material("Madder leather","652926",.38,.22)
    welts=material("Bronze tooling","b56836",.23,.68)
    sections=smooth_path([(.0001,-.012,.009,.028),(.023,-.006,.007,.040),(.037,.014,.006,.055),
                          (.042,.040,.006,.061),(.041,.061,.006,.065),(.035,.095,.017,.071),
                          (.031,.123,.033,.074),(.032,.149,.044,.083),(.033,.174,.046,.099),
                          (.020,.193,.046,.101),(.0001,.199,.049,.10)],6)
    width,y,sole,top=[part[:,None] for part in sections.T]
    angle=circle(72)[None,:]
    radius=width*(.911+.19*np.cos(angle))
    elevation=(.5-.5*np.cos(angle))**2.15
    z=sole+(top-sole)*elevation
    x=radius*np.sin(angle)
    grid("Satin",slipper,satin,xyz(x,y,z),True,True)
    under=np.linspace(-1.,1.,21)[None,:]
    lining=xyz(width*.90*under,y,sole+.0022*under**2-.005)
    grid("Leather sole",slipper,leather,lining)
    for direction in [-1,1]:
        arc("Welt",slipper,leather,[xyz(.868*direction*width,y,sole-.001)[:,0]],.0035)
        arc("Gilt welt",slipper,gold,[xyz(.89*direction*width,y,sole+.0035)[:,0]],.00125)
        stem=xyz(direction*(width[:,0]*.864),y[:,0],sole[:,0]+.006)
        spheres("Saddle stitch",slipper,thread,stem[1:-2:2],(.00096,.00133,.00073),8)
    ankle=smooth_path([(.005,.03,.026,.006),(.034,.073,.047,.024),(.031,.103,.067,.026),
                       (.028,.129,.084,.03),(.027,.153,.095,.034),(.014,.173,.086,.025),(.0001,.187,.077,.005)],5)
    grid("Silk stocking",slipper,ivory,xyz(ankle[:,0:1]*np.cos(angle),ankle[:,1:2],ankle[:,2:3]+ankle[:,3:4]*np.sin(angle)),True,True)
    arch=lathe("Heel",slipper,welts,[(.011,0.,.014),(.013,.006,.015),(.014,.029,.017),(.027,.042,.026),(.029,.045,.025)],4,32)
    arch.location[1]=.162
    oval("Heel rim",slipper,gold,.014,.016,.012,.0014,.162)
    oval("Leather heel",slipper,leather,.012,.014,.001,.002,.162)
    for index in range(2):
        t=np.linspace(0,pi,48)
        band=xyz((.032+.003*index)*np.cos(t),.074+.036*index+.008*np.sin(t),.039+.015*index+(.050+.019*index)*np.sin(t))
        arc("Strap",slipper,satin,[band],.0046,4)
        for direction in [-1,1]:
            arc("Strap edge",slipper,gold,[band+[0,direction*.0039,.0011]],.00113,2)
        jewel("Sapphire clasp",slipper,gold,(side*.033,.075+.036*index,.061+.011*index),.0076)
        jewel("Pearl clasp",slipper,pearl,(side*.037,.075+.036*index,.061+.011*index),.005)
    for direction in [-1,1]:
        sweep("Filigree",slipper,thread,[(0,.048,.063),(.025*direction,.047,.052),
              (.038*direction,.055,.033),(.032*direction,.106,.046),(.030*direction,.145,.052),
              (.031*direction,.178,.071),(.021*direction,.19,.083),(0,.199,.101)],.0015)
        sweep("Vein",slipper,gold,[(0,.018,.053,1),(.019*direction,.016,.047,.91),
              (.032*direction,.033,.038,.77),(.031*direction,.046,.044,.08)],.0016)
        arc("Laurel",slipper,thread,[smooth_path([(0,.022,.061),(.016*direction,.021,.056),(.030*direction,.042,.043)])],.001)
        for petal in range(4):
            branch=place("Honeysuckle",slipper,position=(.010*direction+.0061*direction*petal,.021+.006*petal,.056-.0037*petal))
            branch.rotation_euler=(-.55,.45*direction,-.11*direction)
            jewel("Bud",branch,thread,(0,0,.003),(.0016,.0016,.005),10)
    filigree(slipper,gold,(0,.016,.054),.047).rotation_euler[0]=-1.23
    jewel("Dew setting",slipper,gold,(0,.022,.062),.008)
    jewel("Dew",slipper,sapphire,(0,.021,.065),.0067,14,False)
    jewel("Dew sparkle",slipper,glint,(.002,.018,.070),.0011,10)
    return slipper
