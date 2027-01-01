from geometry import *

face_profile = smooth_path([
    [.00001,.062,-.094], [.024,.073,-.089], [.055,.082,-.076],
    [.082,.089,-.055], [.099,.095,-.030], [.104,.096,-.008],
    [.105,.100,.022], [.103,.098,.055], [.091,.090,.084],
    [.064,.063,.109], [.041,.038,.118], [.0001,0.,.124]
],14)

def chin(z):
    return -.061*np.clip((-.048-z)/.046,0,1)**2

def face_depth(x,z):
    radius = np.interp(z,face_profile[:,2],face_profile[:,0])
    depth = np.interp(z,face_profile[:,2],face_profile[:,1])
    return chin(z)-(depth+chin(z))*np.sqrt(np.maximum(0.,1-(x/radius)**2)) + features(x,z)

def features(x,z):
    def gaussian(center,width,height,vertical):
        return np.exp(-((np.abs(x)-center)/width)**2 - ((z-height)/vertical)**2)
    return (.0026*gaussian(.043,.022,.005,.02)
           -.0045*gaussian(.055,.027,-.024,.024)
           -.005*gaussian(.0,.010,-.009,.027)
           -.012*gaussian(.0,.011,-.026,.009)
           -.003*gaussian(.010,.006,-.029,.004)
           -.004*gaussian(.0,.034,-.050,.014)
           -.003*gaussian(.0,.024,-.078,.014)
           +.001*gaussian(.029,.004,-.046,.004))

def complexion(parent):
    skin = material("Porcelain","ffc598",.50,0,0,Subsurface_Weight=.11,Subsurface_Scale=.004,Specular_IOR_Level=.31)
    input_colour(skin)
    angle = circle(168)[None,:]
    height = np.linspace(-.094,.124,160)[:,None]
    x = np.interp(height,face_profile[:,2],face_profile[:,0])*np.sin(angle)
    z = np.broadcast_to(height,x.shape)
    c = np.cos(angle)
    y = chin(height)-(np.interp(height,face_profile[:,2],face_profile[:,1])+chin(height))*c + features(x,z)*np.maximum(c,0)**.45
    head = grid("Andor",parent,skin,xyz(x,y,z),True)
    tones = np.zeros((*z.shape,3)) + colour('ffccac')
    for center,width,h,high,shade,amount in [
        (.057,.031,-.024,.020,"ff6459",.80),(.039,.027,.012,.015,"c36150",.53),
        (.0,.014,-.028,.009,"fa806a",.52),(.0,.028,-.051,.009,"f58f74",.48),
        (.0,.043,-.069,.012,"fff3df",.15),(.07,.044,.052,.025,"ec9a6a",.24)]:
        blend = amount*np.exp(-((np.abs(x)-center)/width)**2-((z-h)/high)**2)*(c>0)
        tones += (colour(shade)-tones)*blend[...,None]
    tint(head,tones)
    jaw = np.clip((-.048 - z)/.046, 0., 1.)**1.42 * (.5+.5*np.cos(angle))
    def expression(joy, wonder):
        lowered = z - (.0074*joy + .0034*wonder)*jaw
        update(head,xyz(x,y,lowered))
    ear = material("Peach","fc9f84",.44,0,0,Subsurface_Weight=.15,Subsurface_Scale=.002)
    for side in [-1,1]:
        jewel("Ear",parent,ear,(side*.102,.0,-.014),(.013,.011,.024))
        jewel("Helix",parent,ear,(side*.108,-.007,-.012),(.005,.006,.016))
        nostril = material("Nostril","993d32",.76)
        lateral = side*.008
        jewel("Nose",parent,nostril,(lateral,face_depth(lateral,-.0317),-.0317),(.0018,.00032,.00054),16)

    return expression

def arch(parent, name, surface, paths, width, offset):
    projected = []
    for controls in paths:
        x,z,radius = smooth_path(controls,10).T
        projected.append(np.column_stack((x,face_depth(x,z)-offset,z,np.maximum(.01,radius))))
    return arc(name,parent,surface,projected,width,3)

def eyes(parent):
    porcelain = material('Eye white','fffbf8',.30,0,0,Coat_Weight=.092,Coat_Roughness=.28,Specular_IOR_Level=.13)
    input_colour(porcelain,lit=.18)
    lashes = material('Velvet lashes','290f1d',.55,0,0,Specular_IOR_Level=.18)
    eyelid = material('Eyelid fold','c16856',.61)
    linen = material('Eyebrow','9a5427',.72,0,0,Specular_IOR_Level=.11)
    satin=material("Tear line","ffe3ca",.14,0,.14,Coat_Weight=.6)
    width = .02345
    local = np.linspace(-1,1,125)[None,:]
    amount = np.linspace(0,1,75)[:,None]
    shape = np.maximum(0.,1-local**2)**.82
    def pose(side,openness,horizontal,vertical,joy=0.,wonder=0.):
        x = side*(.041+local*width)
        base = .00104*local+(-.0043+.004*joy+.0024*(1-openness))*shape
        bottom = base-.0059*shape*openness
        top = base+.0205*shape*openness
        z = bottom*(1-amount)+top*amount
        y = face_depth(x,z)-.00032-.0044*shape*np.sin(amount*pi)*openness
        points = xyz(x,y,z)
        iris_x = (side*x-.0392-side*horizontal)/(.0145-.0012*wonder)
        iris_z = (z-.0030-vertical-.0012*joy)/(.0152-.0013*wonder)
        radius = np.hypot(iris_x,iris_z)
        angle = np.arctan2(iris_x,iris_z)
        iris = colour("0a1242") + np.clip(.28-.66*iris_z,0,1)[...,None]*colour('155cb6')
        rays = .5+.28*np.sin(58*angle+radius*6)+.22*np.sin(107*angle-radius*4)
        iris += (rays*np.exp(-((radius-.69)/.20)**2)*(.7-.61*iris_z))[...,None]*colour("1571af")
        ink = colour('120d27')
        iris = iris*(1-np.clip((radius-.84)*7,0,1)[...,None]*.95)+ink
        iris += np.exp(-((radius-.56)/.055)**2)[...,None]*colour("317eb7")
        iris = np.where((radius<.526)[...,None],ink,iris)
        whites = colour("fff8f3")*(1-.49*amount[...,None]**2)
        pigment = np.where((radius<1)[...,None],iris,whites)
        pigment *= (1-.61*amount[...,None]**5)
        for center_x,center_z,size in [(-.39,.46,.254),(.46,.20,.087),(.27,-.49,.058),(-.57,-.32,.048)]:
            distance = (iris_x-side*center_x)**2+(iris_z-center_z)**2
            pigment += np.exp(-(distance/size**2)**2)[...,None]*colour("fff8ee")*2.15
        return points,pigment
    def liner(side,openness,joy,glance,wonder=0.):
        x = side*(.041+local[0]*width)
        base = .00104*local[0]+(-.0043+.004*joy+.0024*(1-openness))*shape[0]
        top = base+.0205*shape[0]*openness
        bottom = base-.0059*shape[0]*openness
        shape_top = .52+.52*local[0]+.64*shape[0]
        line = np.column_stack((x,face_depth(x,top)-.0008,top,shape_top))
        tail = np.array([[side*.067,face_depth(side*.067,.003)-.0009,.0047,.74],
                         [side*.071,face_depth(side*.071,.007)-.001,.008,.01]])
        paths = [np.concatenate((line,tail)),np.column_stack((x,face_depth(x,bottom)-.00036,bottom,.2*(local[0]+1)**2*.47))]
        for index in [89,98,105,112,118,122]:
            start = line[index,:3]
            distance = .003+(index-89)*.000115
            end = start+np.array([side*distance*.82,-.001,distance])
            paths.append(smooth_path([[*start,.50],[*((start+end)*.5+(0,-.0018,-.00045)),.33],[*end,.001]],4))
        z = top+.0048*shape[0]
        fold = np.column_stack((x,face_depth(x,z)-.00015,z,shape[0]*.3))
        rim = np.column_stack((x,face_depth(x,bottom)-.0007,bottom+.00068,.4*shape[0]))
        brow_x,brow_z,radius=smooth_path([[.018,.028,.1],[.026,.031,.82],[.040,.034,.92],
                                       [.052,.033,.69],[.067,.028,.045]],10).T
        active=(.0025*joy-.002*(1-openness)+.73*side*glance)
        brow_z+=active*(1-.39*brow_x/width)+.00322*joy*(1-brow_x/.1)
        brow_z += (.008 + side*.0016)*wonder*(1.29-brow_x/.11)
        brow=np.column_stack((side*brow_x,face_depth(side*brow_x,brow_z)-.00096,brow_z,radius))
        return paths,fold,rim,brow
    details = []
    for side in [-1,1]:
        points,values = pose(side,1,0,0)
        eye = grid('Sapphire eyes',parent,porcelain,points,reverse=side<0)
        layer = tint(eye,values)
        lines,fold,rim,eyebrow = liner(side,1,0.,0.)
        lash = arc('Eyelashes',parent,lashes,lines,.00145)
        lid = arc('Lid',parent,eyelid,[fold],.00135)
        shine=arc('Tear line',parent,satin,[rim],.00134)
        brow=arc('Arch',parent,linen,[eyebrow],.00219)
        details.append((side,eye,layer,lash,lid,shine,brow))
    def gaze(openness,horizontal,vertical,joy,wonder):
        for side,eye,layer,lash,lid,shine,brow in details:
            points,values = pose(side,openness,horizontal,vertical,joy,wonder)
            set_tint(layer,values)
            update(eye,points)
            lines,fold,rim,eyebrow = liner(side,openness,joy,horizontal,wonder)
            for spline,coords in zip([*lash.data.splines,lid.data.splines[0],shine.data.splines[0],brow.data.splines[0]],[*lines,fold,rim,eyebrow]):
                spline.points.foreach_set('co',np.column_stack((coords[:,:3],np.ones(len(coords)))).astype(np.float32).ravel())
    return gaze

def smile(parent):
    lips = material('Rose','eb7566',.48,0,0,Subsurface_Weight=.11,Subsurface_Scale=.002)
    mouth = material('Smile','611c26',.62)
    ivory = material('Ivory','fff6e7',.48,0,.14)
    tongue = material('Tongue','ed716f',.4,0,.12)
    width = np.linspace(-1,1,53)[None,:]
    height = np.linspace(0,1,9)[:,None]
    def expression(joy,wonder=0.):
        x = width*(.020+.012*joy-.0096*wonder)
        curve = (1-width**2)**(1.-.41*wonder)
        upper = -.050+.0058*width**2*(.43+.61*joy-wonder) - .00058*np.cos(width*6) + .002*joy
        upper += .0039*wonder*curve + .0013*joy*width
        lower = upper-curve*(.0008+.0233*joy+.012*wonder)
        def surface(bottom, top, offset, fullness):
            z = (1-height)*bottom+height*top
            jaw = np.clip((-.048 - z)/.046, 0., 1.)**1.42
            return xyz(x,face_depth(x,z)-offset-fullness*np.sin(height*pi)*curve,z-(.0074*joy+.0034*wonder)*jaw)
        return [surface(lower,upper,.00034,0),surface(lower-.0034*curve,lower,.0005,.0017),
                surface(upper,upper+.0017*curve,.00036,.00065),surface(upper-.0058*curve*joy,upper,.00058,0),
                surface(lower,lower+curve**2*.009*joy,.00055,.00036)]
    meshes = [grid("Smile",parent,surface,points) for surface,points in zip([mouth,lips,lips,ivory,tongue],expression(.12))]
    def move(joy,wonder):
        for item,points in zip(meshes,expression(joy,wonder)):
            update(item,points)
    return move

def portrait(parent):
    jaw, gaze, mouth = complexion(parent), eyes(parent), smile(parent)
    def perform(line):
        joy,wonder=line[11],line[32]
        jaw(joy,wonder)
        gaze(line[10],line[12],line[13],joy,wonder)
        mouth(joy,wonder)
    return perform
