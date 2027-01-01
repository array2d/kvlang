import gzip
from geometry import *
from produce import water_impacts, contact

def optical_water(name):
    surface=material(name,'eef9ff',.034,0,0,Transmission_Weight=1.0,IOR=1.333)
    tree=surface.node_tree
    nodes=tree.nodes
    output=nodes['Material Output']
    water=nodes['Principled BSDF']
    mix=nodes.new('ShaderNodeMixShader')
    shadow=nodes.new('ShaderNodeLightPath')
    clear=nodes.new('ShaderNodeBsdfTransparent')
    tree.links.new(shadow.outputs['Is Shadow Ray'],mix.inputs[0])
    tree.links.new(water.outputs[0],mix.inputs[1])
    tree.links.new(clear.outputs[0],mix.inputs[2])
    tree.links.new(mix.outputs[0],output.inputs[0])
    return surface

def marble():
    surface=material("Midnight lapis","081530",.205,.37)
    nodes=surface.node_tree.nodes
    links=surface.node_tree.links
    shader=nodes['Principled BSDF']
    pattern=nodes.new("ShaderNodeTexNoise")
    pattern.inputs['Scale'].default_value=5.
    pattern.inputs['Distortion'].default_value=1.48
    pattern.inputs['Detail'].default_value=7.
    levels=nodes.new("ShaderNodeValToRGB")
    ramp=levels.color_ramp
    ramp.elements[0].position=.22
    ramp.elements[0].color=rgba("080c20")
    ramp.elements[1].position=.81
    ramp.elements[1].color=rgba("16264d")
    for position,pigment in [(.469,"131f48"),(.5,"233469"),(.539,"102354"),(.65,"0a112b")]:
        ramp.elements.new(position).color=rgba(pigment)
    links.new(pattern.outputs["Fac"],levels.inputs[0])
    links.new(levels.outputs[0],shader.inputs["Base Color"])
    return surface

def compass():
    depth=-.021
    stone=marble()
    grid("Pool bed",None,stone,polar(np.array([[.00001],[5.16]]),circle(320)[None,:],depth),True,True)
    chart=material("Star chart","f7ab4b",.28,.76,.32)
    stars=material("Gilt stars","ffd790",.26,.64,1.25)
    for radius in [.46,.9,.94,1.29,1.62,1.66,2.18,2.74,2.77,2.88,3.36,3.4,4.12,4.36,4.42,4.58]:
        width=.0045 if radius<3 else .007
        grid("Instrument rings",None,chart,polar(np.array([[radius-width],[radius+width]]),circle(256)[None,:],depth+.001),True,True)
    marks=[]
    for index,angle in enumerate(circle(180)):
        size=.035
        if index%5==0: size=.071
        marks.append(polar(np.array([2.79,2.79+size]),angle,depth+.002))
    arc("Minute scale",None,chart,marks,.0022,1)
    star_points=[]
    for i,angle in enumerate(circle(12)):
        star_points.append(polar(np.array([.04,1.66]),angle,depth+.002))
        star_points.append(polar(np.array([1.66,2.74]),angle+.26,depth+.002))
        star_points.append(polar(np.array([1.66,2.74]),angle-.26,depth+.002))
        for distance,scale in [(.925,.038),(1.65,.079),(2.76,.155),(3.377,.051)]:
            emblem=star("Compass jewel",None,stars,polar(distance,angle,depth+.002),scale,8,.19)
            emblem.rotation_euler=(pi/2,0,angle)
            emblem.scale.y=.061
        phase=angle+circle(62)
        arc("Epicycle",None,chart,[polar(.65,phase,.0)+polar(1.,angle,depth+.002)],.0024,1,True)
        for coordinate in [angle+.11,angle+.41]:
            star_points.append(polar(np.array([2.88,3.36]),coordinate,depth+.002))
    arc("Constellations",None,chart,star_points,.0025,1)
    random=np.random.default_rng(536)
    particles=random.random(890)
    spheres("Gold dust",None,stars,polar(4.42*np.sqrt(particles),random.uniform(0,tau,890),depth+.001),
            random.uniform(.001,.008,(890,1))*[1.,1.,.26],6)
    return chart

def smooth(fraction):
    value=np.clip(fraction,0.,1.)
    return value*value*(3.-2.*value)

def water_height(x,y,seconds,contacts):
    z=.00064*np.sin(x*13.76+y*5.31-seconds*2.2)+.00032*np.sin(y*21.43-x*8.5+seconds*3.51)
    for when,left,depth,intensity in contacts:
        t=seconds-when
        if 0<=t<2.6:
            radius=np.hypot(x-left,y-depth)
            wavelength=radius-.040-1.08*t
            amplitude=intensity*.011*np.exp(-1.60*t)*np.exp(-((wavelength+.055)/(.073+.035*t))**2)
            z+=amplitude*np.cos(47*wavelength+2.93*t)
    return z

class Collision:
    def __init__(self,surface,path,vertices,feet,impact,shots):
        self.visible=(shots==shots[impact])
        self.impact=impact
        self.path=path
        self.object=place("Shallows",None,bpy.data.meshes.new("Shallows"))
        assign(self.object.data, surface)
        self.origin,self.domain=contact(feet,impact)
        self.center=smooth((.989-self.radius(vertices[...,0],vertices[...,1]))*21)

    def radius(self,x,y):
        return np.hypot((x-self.origin[0])/.396,(y-self.origin[1]-.006)/.30)

    def pose(self,seconds,contacts,surround):
        frame=round(seconds*frame_rate)
        age=frame-self.impact
        present=-1<=age<42 and bool(self.visible[frame])
        self.object.hide_render=self.object.hide_viewport=not present
        if not present:
            return
        with gzip.open(self.path/str(self.impact)/"mesh"/f"fluid_mesh_{age+23:04}.bobj.gz") as stream:
            number=lambda: int.from_bytes(stream.read(4),"little")
            points=np.frombuffer(stream.read(number()*12),'<f4').reshape(-1,3)*.89
            points+=(*self.domain,.109)
            stream.seek(number()*12,1)
            faces=np.frombuffer(stream.read(number()*12),'<i4').reshape(-1,3)
        x,y,z=points.T
        radius=self.radius(x,y)
        level=np.percentile(z,69)
        wave=water_height(x,y,seconds,contacts)
        weight=smooth((1.-radius)/.30)
        strength=smooth((age+2)/3)*smooth((42-age)/14)
        visible=(z>level-.026)&(radius<1.075)
        faces=faces[np.all(visible[faces],axis=1)]
        z[:]=wave-.0005+weight*strength*(z-level)
        surround-=self.center*.046
        shape=self.object.data
        shape.clear_geometry()
        shape.from_pydata(points.tolist(),[],faces.tolist())
        shape.polygons.foreach_set("use_smooth",np.ones(len(faces),bool))
        shape.update()

class Ripples:
    def __init__(self,feet,path,shots):
        self.chart=compass()
        self.contacts=[]
        for frame,foot in np.argwhere(feet[:,:,5]>0):
            x,y,_,_,_,impact=feet[frame,foot]
            intensity=min(.95,.22+.55*impact)
            if frame==frame_rate: intensity=.95
            self.contacts.append((frame/frame_rate,x,y,intensity))
        surface=optical_water("Shallow spring")
        radius=np.concatenate((np.linspace(.00005,1.72,239),np.linspace(1.73,4.55,93)))
        self.vertices=polar(radius[:,None],circle(686)[None,:],0.)
        self.water=grid("Reflecting pool",None,surface,self.vertices,True,True)
        self.foreground=[Collision(surface,path,self.vertices,feet,frame,shots) for frame in water_impacts]
        self.splashes=[Splash(surface,number) for number in range(3)]

    def pose(self,motion):
        seconds=motion[0]
        self.chart.node_tree.nodes['Principled BSDF'].inputs['Emission Strength'].default_value=.18+motion[26]*.62
        x,y=self.vertices[...,0],self.vertices[...,1]
        z=water_height(x,y,seconds,self.contacts)
        for liquid in self.foreground:
            liquid.pose(seconds,self.contacts,z)
        self.vertices[...,2]=z
        update(self.water,self.vertices)
        for item in self.splashes:
            item.hide()
        for index,(when,left,depth,intensity) in enumerate(self.contacts):
            if 0<=seconds-when<.63:
                self.splashes[index%3].pose(seconds-when,left,depth,intensity)

class Splash:
    def __init__(self,material,seed):
        random=np.random.default_rng(930+seed)
        self.number=425
        angle=random.uniform(0,tau,self.number)
        self.velocity=polar(random.uniform(.19,1.46,self.number),angle,random.uniform(.34,2.,self.number))
        self.seeds=polar(random.uniform(.039,.073,self.number),angle,.0)
        self.size=.00061+.0039*random.random((self.number,1))**2
        self.release=random.uniform(0,.095,(self.number,1))
        self.drops=spheres("Spray",None,material,np.zeros((self.number,3)),self.size,10)
        self.initial=np.array([v.co[:] for v in self.drops.data.vertices]).reshape(self.number,-1,3)

    def pose(self,t,x,y,strength):
        self.drops.hide_render=self.drops.hide_viewport=False
        age=np.maximum(t-self.release,0.)
        velocity=self.velocity*(.49+strength*.67)
        positions=self.seeds+velocity*age
        positions[:,2:3]-=4.905*age*age
        drop_size=smooth(positions[:,2:3]*112)
        positions[:,2]=np.maximum(-.01,positions[:,2])
        shape=self.initial*(.61+.52*strength)
        shape[:,:,2]*=1.+.67*np.exp(-11*age)
        update(self.drops,positions[:,None]+drop_size[:,None]*shape+[x,y,0.])

    def hide(self):
        self.drops.hide_render=self.drops.hide_viewport=True
