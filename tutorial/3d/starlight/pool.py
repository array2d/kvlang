from geometry import *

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

class Ripples:
    def __init__(self,feet):
        self.chart=compass()
        self.contacts=[]
        for frame,foot in np.argwhere(feet[:,:,5]>0):
            x,y,_,_,_,impact=feet[frame,foot]
            intensity=min(.95,.22+.55*impact)
            if frame==24: intensity=.95
            self.contacts.append((frame/24,x,y,intensity))
        surface=optical_water("Shallow spring")
        radius=np.concatenate((np.linspace(.00005,1.72,239),np.linspace(1.73,4.55,93)))
        self.vertices=polar(radius[:,None],circle(686)[None,:],0.)
        self.water=grid("Reflecting pool",None,surface,self.vertices,True,True)
        self.splashes=[Splash(surface,number) for number in range(3)]

    def pose(self,motion):
        seconds=motion[0]
        self.chart.node_tree.nodes['Principled BSDF'].inputs['Emission Strength'].default_value=.18+motion[26]*.62
        x,y=self.vertices[...,0],self.vertices[...,1]
        z=.00064*np.sin(x*13.76+y*5.31-seconds*2.2)+.00032*np.sin(y*21.43-x*8.5+seconds*3.51)
        events=[]
        for when,left,depth,intensity in self.contacts:
            t=seconds-when
            if 0<=t<2.6:
                radius=np.hypot(x-left,y-depth)
                wavelength=radius-.040-1.08*t
                amplitude=intensity*.020*np.exp(-1.60*t)*np.exp(-((wavelength+.055)/(.073+.035*t))**2)
                z+=amplitude*np.cos(47*wavelength+2.93*t)
                if t<.63:
                    events.append((t,left,depth,intensity))
        self.vertices[...,2]=z
        update(self.water,self.vertices)
        for index,splash in enumerate(self.splashes):
            if index<len(events):
                splash.pose(*events[index])
            else:
                splash.hide()

class Splash:
    def __init__(self,material,seed):
        random=np.random.default_rng(930+seed)
        self.root=place("Shoe impact",None)
        self.angle=circle(224)[None,:]
        self.u=np.linspace(0,1,12)[:,None]
        self.profile=(.49+.14*np.sin(self.angle*8)+.16*np.sin(17*self.angle+.6)+.17*np.sin(11*self.angle-1.19))
        spray=optical_water("Foam")
        coating=spray.node_tree.nodes['Principled BSDF']
        coating.inputs['Emission Color'].default_value=rgba("77cfee")
        coating.inputs['Emission Strength'].default_value=.072
        coating.inputs['Roughness'].default_value=.070
        self.crown=grid("Crown splash",self.root,spray,polar(.026+.1*self.u,self.angle,self.u),True)
        sheet=self.crown.modifiers.new("Surface tension","SOLIDIFY")
        sheet.thickness=.00046
        self.number=320
        angle=random.uniform(0,tau,self.number)
        self.velocity=polar(random.uniform(.22,1.47,self.number),angle,random.uniform(.33,2.32,self.number))
        self.seeds=polar(.039,angle,.0)
        self.size=random.uniform(.0008,.0055,(self.number,1))**1.02
        self.drops=spheres("Spray",self.root,material,np.zeros((self.number,3)),self.size,8)
        self.initial=np.array([v.co[:] for v in self.drops.data.vertices]).reshape(self.number,-1,3)

    def pose(self,t,x,y,strength):
        self.root.location=(x,y,0.)
        u=self.u
        pulse=1.-np.clip((t-.14)/.22,0.,1.)
        velocity=.24+strength*1.24
        height=np.maximum(0.,velocity*t-4.905*t*t)*self.profile**1.37
        radius=.045+t*.73+u**1.4*.045*pulse+.008*np.sin(self.angle*9+u*3)*u+.008*np.cos(17*self.angle+3*t)*u**4
        points=polar(radius,self.angle+.031*np.sin(8*self.angle+u*3)*u,-.006+u*(height+.003)+.004*np.sin(32*self.angle-5*t)*u**5*pulse)
        update(self.crown,points)
        positions=self.seeds+self.velocity*t*(.49+strength*.67)
        positions[:,2]-=4.905*t*t
        drop_size=np.clip(positions[:,2:3]*84,0.,1.)
        positions[:,2]=np.maximum(-.01,positions[:,2])
        shape=self.initial*(.56+.60*strength)*[1.,1.,1.+.42*np.exp(-8*t)]
        update(self.drops,positions[:,None]+drop_size[:,None]*shape)

    def hide(self):
        self.root.location.z=-3.
