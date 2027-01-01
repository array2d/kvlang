from geometry import *

honey = material("Burnished honey","d78632",.39,.18,Anisotropic=.42)
wheat = material("Wheat","f6ae4e",.36,.18,Anisotropic=.42)
umber = material("Burnt sugar","ad551a",.43,.22)
pollen = material("Golden flax","ffe099",.27,.18,.60,Anisotropic=.4)
blue = material("Blue silk","164094",.41,.18)

def filaments(name,parent,surface,points,radii):
    rows,columns = points.shape[:2]
    hair = bpy.data.hair_curves.new(name)
    hair.add_curves([columns]*rows)
    hair.position_data.foreach_set('vector',np.ascontiguousarray(points,dtype=np.float32).ravel())
    radius = hair.attributes.new("radius",'FLOAT','POINT')
    radius.data.foreach_set('value',np.broadcast_to(radii,(rows,columns)).astype(np.float32).ravel())
    assign(hair,surface)
    return place(name,parent,hair)

def frames(path,normal):
    tangent = unit(np.gradient(path,axis=0))
    lateral = unit(np.cross(tangent,normal))
    outward = unit(np.cross(lateral,tangent))
    return lateral,outward

class Locks:
    def __init__(self,parent):
        self.parent = parent
        self.random = np.random.default_rng(23)
        self.batches = {}
        self.surfaces = [honey,wheat,umber,pollen]

    def add(self,path,normal,radius,depth=1.,shade=0,hairs=68):
        lateral,outward = frames(path,normal)
        radius = np.broadcast_to(radius,(len(path),))[:,None]
        around = circle(24)
        def section(angle,distance):
            across = lateral[:,None]*np.cos(angle)[...,None]
            above = outward[:,None]*np.sin(angle)[...,None]*depth
            return path[:,None]+radius[:,None]*distance*(across+above)
        grid("Lock",self.parent,self.surfaces[shade],section(around,1.),True,True)
        phase = self.random.uniform(0,tau,(1,hairs))
        t = np.linspace(0,1,len(path))[:,None]
        angle = phase+.077*np.sin(t*6+phase*25)
        loose = self.random.random((1,hairs))**7
        scale = 1.006+loose*(.035+.095*np.sin(pi*t))+.013*np.cos(9*t+phase*15)
        points = section(angle,scale[...,None]).transpose(1,0,2)
        widths = self.random.uniform(.000055,.000145,(hairs,1))*np.power(np.sin(t.T*pi),.25)
        colours = self.random.choice([0,1,2,3],hairs,p=[.24,.35,.20,.21])
        for shade in range(4):
            keep = colours==shade
            self.batches.setdefault((len(path),shade),[]).append((points[keep],widths[keep]))

    def lock(self,controls,side,depth=.55,shade=0,hairs=95):
        path = smooth_path(controls,8)
        path[:,0] *= side
        centers = path[:,:3]
        self.add(centers,centers-[0,.008,.012],np.maximum(path[:,3],.00007),depth,shade,hairs)

    def braid(self,path,normal,radius):
        lateral,outward = frames(path,normal)
        t = np.linspace(0,tau*4,len(path))[:,None]
        for strand in range(3):
            phase = t+tau*strand/3
            centers = path+radius*(lateral*np.cos(phase)+.51*outward*np.sin(2*phase))
            self.add(centers,normal,radius*.80,.89,[0,1,0][strand],60)

    def finish(self):
        for (count,shade),batch in self.batches.items():
            points,widths = zip(*batch)
            filaments("Strands",self.parent,self.surfaces[shade],np.concatenate(points),np.concatenate(widths))

def cap(parent,locks):
    angle = circle(192)[None,:]
    row = np.linspace(0,1,56)[:,None]
    bound = np.interp(np.arccos(np.cos(angle)),[0,.18,.6,1.,1.5,pi],[.088,.091,.059,.009,-.031,-.074])
    latitude = np.arcsin((bound-.012)/.136)*(1-row)+row*pi*.5
    points = xyz(.113*np.cos(latitude)*np.sin(angle),.002-.112*np.cos(latitude)*np.cos(angle),.014+.127*np.sin(latitude))
    grid("Crown of hair",parent,umber,points,True)
    for side in (-1,1):
        for index,t in enumerate(np.linspace(-.90,1.91,20)):
            sweep_angle = np.linspace(-.039+.019*sin(4*t),1,49)
            around = t+.19*np.sin(sweep_angle*pi)*sin(t+.1)
            arc_length = sweep_angle*(1.53+.24*np.sin(t))
            depth = np.cos(arc_length)*np.sin(around)
            path = xyz(side*.118*np.sin(arc_length),.003+.124*depth+.010*sweep_angle,.014+.129*np.cos(arc_length)*np.cos(around)-.011*sweep_angle)
            locks.add(path,path-[0,.01,.01],.007+.010*(1-sweep_angle**4),.78,1 if index%4==1 else 0,175)
        for index in range(6):
            lift = .010*index
            locks.lock([
                [.002,-.075+lift,.109+.55*lift,.006],
                [.017,-.097+lift,.109+.59*lift,.017],
                [.037,-.106+lift,.095+.80*lift,.019],
                [.056,-.103+lift,.067+.85*lift,.020],
                [.083,-.078+lift,.043+.86*lift,.017],
                [.111,-.040+lift,.030+.44*lift,.012],
                [.118,.016+lift,-.002+.42*lift,.002]
            ],side,.56,[1,0,0,1,0,1][index],250)
        locks.lock([[.003,-.083,.104,.005],[.017,-.109,.099,.009],[.032,-.115,.076,.012],
                    [.052,-.107,.057,.008],[.072,-.098,.049,.004],[.091,-.078,.045,.0001]],side,.60,1,142)
        locks.lock([[.025,-.084,.100,.009],[.06,-.097,.065,.010],[.086,-.075,.032,.012],
                    [.102,-.057,-.003,.010],[.092,-.062,-.039,.006],[.081,-.054,-.052,.0001]],side,.54,0)
        locks.lock([[.074,-.066,.051,.006],[.088,-.065,.012,.007],[.096,-.064,-.009,.005],
                    [.086,-.071,-.036,.003],[.073,-.086,-.040,.001],[.070,-.085,-.037,.0001]],side,.60,1)
        locks.lock([[.096,-.046,.009,.006],[.108,-.034,-.030,.007],[.098,-.044,-.070,.004],
                    [.086,-.033,-.092,.002],[.092,-.025,-.114,.00005]],side,.64)
    locks.lock([[.001,-.087,.09,.004],[.011,-.110,.092,.009],[.024,-.118,.074,.008],
                [.016,-.118,.052,.004],[.004,-.112,.048,.001],[.001,-.109,.051,.00005]],1,.52,1)

def rosette(parent,locks,side):
    center = np.array([side*.116,-.040,.008])
    normal = np.array([side*.586,-.808,.059])
    tangent = np.array([.81,side*.586,0])
    upright = np.cross(normal,tangent)
    t = np.linspace(0,tau,126)[:,None]
    radial = tangent*np.sin(t)+upright*np.cos(t)
    jewel("Coiled braid",parent,umber,center,(.019,.018,.029))
    locks.braid(center+.009*normal+.030*radial,normal,.0113)
    inner = center+.020*normal + .018*(t/tau)*radial
    locks.add(inner,normal,.010,.93,1,120)
    t = np.linspace(0,pi*.5,109)
    path = xyz(side*.124*np.cos(t),-.026+.170*np.sin(t),-.006-.029*np.sin(t))
    locks.braid(path,unit(path),.009)
    for i in range(4):
        petal = jewel("Cornflower",parent,sapphire,center-.023*tangent*side+.028*upright+.018*normal,(.0038,.0038,.010))
        petal.rotation_euler[1]=pi*i/4.
    jewel("Bead",parent,gold,center-.023*tangent*side+.028*upright+.023*normal,.004)

def hairband(parent):
    locks=Locks(parent)
    arc_length=np.linspace(0.,1.,137)
    for side in (-1,1):
        theta=1.706*(1.-arc_length)
        path=xyz(.121*side*np.sin(theta),.136*np.cos(theta),.017-.025*arc_length**1.21)
        normal=unit(path-[.0,.0,.017])
        locks.braid(path,normal,.0082)
        lateral,outward=frames(path,normal)
        wave=arc_length*8.*pi
        twist=path+(.011+.004*np.cos(wave))[:,None]*outward+.010*np.sin(wave[:,None])*lateral
        arc("Silk braid",parent,blue,[twist],.00245)
        arc("Gilt thread",parent,gold,[twist+.0022*outward],.00048)
        spheres("Nape pearls",parent,pearl,twist[::17]+.0026*outward[::17],.0027,9)
    locks.finish()
    jewel("Moon clasp",parent,gold,(0,.151,-.008),(.018,.006,.014))
    jewel("Blue enamel",parent,sapphire,(0,.155,-.008),(.015,.006,.012),16,False)
    star("Nape star",parent,glint,(0,.162,-.008),.0082)

def hairstyle(parent):
    locks = Locks(parent)
    cap(parent,locks)
    for side in (-1,1):
        rosette(parent,locks,side)
    locks.finish()
