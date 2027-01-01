from geometry import *

stone=material("Garden stone","77779a",.31,.24)
marble=material("Alabaster","b7bce0",.27,.18)
balcony=material("Night balcony","171932",.31,.35)
horizon=material("Evening haze","5861a6",.61,.04,.72)
foothills=material("Distant ridges","374885",.63,0,.54)
cliffs=material("Midnight peaks","233365",.67,.0,.59)
rock=material("Crag","222951",.60,.07,.56)
tiles=material("Tile","213371",.44,.19,.40)
wall=material("Marble spires","575080",.46,.06,.11)
amber=material("Amber","ff912e",.29,.14,5.)
light=material("Candles","ffdb9f",.33,.24,11.)
cold=material("Dusk","92befe",.44,.20,2.8)

class Buildings:
    def __init__(self):
        self.parts={}

    def create(self,surface,vertices,faces):
        points,indices=self.parts.setdefault(surface,([],[]))
        index=len(points)
        points.extend(vertices)
        indices.extend([tuple(i+index for i in face) for face in faces])

    def column(self,surface,x,y,z,width,height,profiles,count=8):
        angle=circle(count)
        data=np.asarray(profiles)
        rows=polar(data[:,0,None]*width,angle,z+data[:,1,None]*height)+[x,y,0]
        faces=grid_faces(len(rows),count,True)
        faces.append(list(range(count*(len(rows)-1),count*len(rows))))
        self.create(surface,rows.reshape(-1,3).tolist(),faces)

    def box(self,surface,position,size,angle=0):
        x,y,z=position
        dx,dy,dz=size
        corners=[(x+a*cos(angle)-b*sin(angle),y+a*sin(angle)+b*cos(angle),z+c*dz*.5)
                 for c in [-1,1] for a,b in [(-dx/2,-dy/2),(dx/2,-dy/2),(dx/2,dy/2),(-dx/2,dy/2)]]
        self.create(surface,corners,[(0,1,5,4),(1,2,6,5),(2,3,7,6),(3,0,4,7),(4,5,6,7),(3,2,1,0)])

    def finish(self):
        for surface,(points,indices) in self.parts.items():
            mesh(surface.name,None,surface,points,indices,False)

def illuminate():
    sweeps = []
    for surface in (amber, light):
        nodes = surface.node_tree.nodes
        links = surface.node_tree.links
        power = nodes["Principled BSDF"].inputs["Emission Strength"]
        position = nodes.new("ShaderNodeNewGeometry").outputs["Position"]
        projection = nodes.new("ShaderNodeVectorMath")
        projection.operation = 'DOT_PRODUCT'
        projection.inputs[1].default_value = (-.00132, -.00022, -.0045)
        links.new(position, projection.inputs[0])
        sweep = nodes.new("ShaderNodeMapRange")
        sweep.interpolation_type = 'SMOOTHERSTEP'
        links.new(projection.outputs["Value"], sweep.inputs["Value"])
        brightness = nodes.new("ShaderNodeValToRGB")
        curve = brightness.color_ramp
        curve.elements[0].color = (.062, .062, .062, 1.)
        curve.elements.new(.68).color = (1.65, 1.47, 1.22, 1.)
        links.new(sweep.outputs["Result"], brightness.inputs["Fac"])
        intensity = nodes.new("ShaderNodeMath")
        intensity.operation = 'MULTIPLY'
        intensity.inputs[1].default_value = power.default_value
        links.new(brightness.outputs["Color"], intensity.inputs[0])
        links.new(intensity.outputs[0], power)
        sweeps.append(sweep)
    def awaken(wave):
        for sweep in sweeps:
            sweep.inputs["From Min"].default_value = .453 - wave
            sweep.inputs["From Max"].default_value = .472 - wave
    return awaken

def terrace():
    terrace_lights=amber.copy()
    garden=Buildings()
    for size,depth,z,pigment in [(4.59,.18,-.028,stone),(4.635,.13,-.01,marble),(4.7,.23,-.06,balcony)]:
        lathe("Terrace",None,pigment,[(size-.035,-depth),(size,-.015),(size,z),(size-.028,z+.004),(size-.054,z+.004)],2,192)
    for radius,z,weight,pigment in [(4.57,.001,.006,gold),(4.62,.001,.009,terrace_lights),(4.68,.0,.012,gold),
                                    (4.71,.039,.048,marble),(4.71,.090,.017,antique),
                                    (4.71,.461,.026,stone),(4.71,.492,.017,antique),(4.71,.520,.039,marble),(4.71,.557,.005,terrace_lights)]:
        oval("Balustrade",None,pigment,radius,radius,z,weight)
    for index,angle in enumerate(circle(144)):
        x,y,z=polar(4.71,angle,0.)
        if index%9==0:
            garden.column(balcony,x,y,0.,.146,.617,[(1.,0.),(1.,.20),(.78,.23),(.78,.90),(1.,.93),(1.,1.)],8)
            garden.column(gold,x,y,.594,.156,.054,[(1.,0.),(1.,.4),(.83,.92)],8)
            garden.column(stone,x,y,.641,.107,.050,[(1.,0.),(.57,1.)],8)
            jewel("Capstone",None,gold,(x,y,.734),.073,20)
            garden.column(terrace_lights,x,y,.690,.076,.013,[(1.,0.),(1.,1.)],12)
            lamp("Lantern glow","POINT","ff9241",(x*.96,y*.96,.65),3.,.22)
        else:
            garden.column(stone,x,y,.061,.064,.408,
                    [(.92,0.),(.92,.13),(.62,.19),(.86,.28),(.72,.39),(.35,.67),(.38,.79),(.72,.88),(.79,1.)],10)
    garden.finish()

def sky():
    surface=material("Twilight","ffffff",1.)
    tree=surface.node_tree
    nodes=tree.nodes
    links=tree.links
    texture=nodes.new('ShaderNodeTexCoord')
    vector=nodes.new("ShaderNodeSeparateXYZ")
    links.new(texture.outputs["Generated"],vector.inputs[0])
    colour=nodes.new('ShaderNodeValToRGB')
    ramp=colour.color_ramp
    ramp.interpolation='EASE'
    ramp.elements[0].position=.20
    ramp.elements[0].color=rgba("18296e")
    ramp.elements[1].position=.96
    ramp.elements[1].color=rgba("080e30")
    for step,tone in [(.44,"354888"),(.503,"ffb456"),(.548,"b74f63"),(.616,"384493"),(.655,"162d79"),(.79,"080d37")]:
        ramp.elements.new(step).color=rgba(tone)
    links.new(vector.outputs["Z"],colour.inputs[0])
    clouds=nodes.new('ShaderNodeTexNoise')
    clouds.inputs["Scale"].default_value=6.
    clouds.inputs["Detail"].default_value=7.
    clouds.inputs["Roughness"].default_value=.61
    clouds.inputs["Distortion"].default_value=.93
    scale=nodes.new("ShaderNodeVectorMath")
    scale.operation='MULTIPLY'
    scale.inputs[1].default_value=(1.,1.,5.)
    links.new(texture.outputs['Generated'],scale.inputs[0])
    links.new(scale.outputs[0],clouds.inputs[0])
    level=nodes.new('ShaderNodeValToRGB')
    level.color_ramp.elements[0].position=.40
    level.color_ramp.elements[0].color=rgba("16143b")
    level.color_ramp.elements[1].position=.78
    level.color_ramp.elements[1].color=rgba("7066a1")
    links.new(clouds.outputs["Fac"],level.inputs[0])
    add=nodes.new("ShaderNodeMixRGB")
    add.blend_type='ADD'
    add.inputs[0].default_value=.52
    links.new(colour.outputs[0],add.inputs[1])
    links.new(level.outputs[0],add.inputs[2])
    emission=nodes.new("ShaderNodeEmission")
    links.new(add.outputs[0],emission.inputs[0])
    emission.inputs[1].default_value=.81
    links.new(emission.outputs[0],nodes['Material Output'].inputs[0])
    surface.cycles.emission_sampling='NONE'
    sky_dome=jewel("Firmament",None,surface,(0,0,0),270.,112)
    sky_dome.visible_shadow=False
    sky_dome.visible_diffuse=False
    sky_dome.visible_transmission=False
    random=np.random.default_rng(711)
    for count,factor,pigment in [(5600,.17,cold),(390,.21,light.copy())]:
        z=random.uniform(.02,.98,count)
        distance=215*random.uniform(.8,1.,count)
        locations=polar(np.sqrt(1-z*z)*distance,random.uniform(0,tau,count),distance*z)
        stars=spheres("Evening constellations",None,pigment,locations,random.uniform(.15,1.,(count,1))**2*factor,6)
        stars.visible_shadow=False
    for index,pigment in enumerate([cold,glint]):
        angle=random.uniform(.0,tau,3000)
        direction=.436+.182*np.sin(2.1*angle-.575)+random.normal(0,.047,angle.shape)
        sweep=polar(209*np.cos(direction),angle,209*np.sin(direction))
        sizes=random.uniform(.0,1.,(len(angle),1))**2*(.103-.027*index)
        cluster=spheres("Luminous river",None,pigment,sweep,sizes,6)
        cluster.visible_shadow=False
    moonlight()

def moonlight():
    center=np.array([-62.,152.,32.8])
    facing=unit(-center)
    right=unit(np.cross([0.,0.,1.],facing))
    above=np.cross(facing,right)
    sunshine=unit(-.68*facing-.38*right-.63*above)
    t=np.linspace(-pi*.5,pi*.5,133)[:,None]
    sphere=polar(np.cos(t),circle(264)[None,:],np.sin(t))
    surface=material("Earthshine","ffffff",1.,0.,Specular_IOR_Level=0.)
    surface.cycles.emission_sampling='NONE'
    input_colour(surface,lit=1.)
    satellite=grid("Crescent moon",None,surface,center+6.36*sphere,True)
    satellite.visible_shadow=False
    random=np.random.default_rng(126)
    relief=(sphere@random.normal(size=(3,7)))*np.array([3.,6.,11.,19.,30.,53.,97.])
    maria=.79+np.sum(np.sin(relief)*[.17,.14,.11,.093,.081,.063,.045],axis=2)
    sun=np.maximum(0.,np.sum(sphere*sunshine,axis=2))**.39
    earth=np.maximum(0.,np.sum(sphere*facing,axis=2))**.48
    night=colour("414e80")*(.37+.68*earth[...,None])+colour("412c53")
    day=colour("ffdfae")*sun[...,None]*9.7
    tint(satellite,night+day*maria[...,None])

def mountain_range(radius,altitude,surface,seed):
    random=np.random.default_rng(seed)
    a=circle(2304)[None,:]
    u=np.linspace(0,1,33)[:,None]
    ridge=np.zeros_like(a)
    for power in range(3,12):
        total=2**power
        level=np.interp(a*total/tau,np.arange(total),random.normal(size=total),period=total)
        ridge+=level*(.63**(power-3))
    height=altitude+.051*radius*ridge
    creases=np.sin(180*a+u*3)+np.sin(71*a+2*u)+np.sin(391*a-8*u)
    distances=radius*(1-.41*u+.036*ridge+.014*creases+.008*random.normal(size=creases.shape))
    points=polar(distances,a,height-radius*.35*u**1.2-.06*u*radius*ridge+.13*np.sin(85*a-6*u))
    grid("Mountain ridge",None,surface,points,True)

def aqueduct(builder,origin,direction,length,elevation,span):
    offset=np.asarray([*origin,elevation])
    axis=np.array([[cos(direction),sin(direction),0.],[-sin(direction),cos(direction),0.],[0,0,1]])
    for i in range(length):
        position=offset+np.array([(i-.5*length)*span,0.,.0])@axis
        builder.box(stone,position,(span,.31,.14),direction)
        builder.box(amber,position+[0.,0.,.069],(span,.33,.021),direction)
        builder.box(wall,position+np.array([-.50*span,0.,-5.])@axis,(span*.16,.31,10.),direction)
        t=np.linspace(-pi*.5,pi*.5,15)
        arch=xyz(.435*span*np.sin(t),0.,span*(-1.25+1.18*np.cos(t)))
        lower=arch@axis+position
        upper=lower.copy()
        upper[:,2]=position[2]
        builder.create(wall,np.concatenate((lower,upper)).tolist(),grid_faces(2,len(t)))
        builder.create(amber,np.concatenate((lower,lower+[0,0,.023])).tolist(),grid_faces(2,len(t)))
        for side in [-1,1]:
            builder.box(light,np.asarray([.3*span*side,0,.168])@axis+position,(.034,.042,.091),direction)

def palace(city,random,center,scale):
    x,y,z=center
    def turret(x,y,z,size,needle):
        width=size*needle
        city.column(wall,x,y,z,width,size,[(1.23,0.),(1.,.41),(.88,.83),(1.21,.872),(1.21,1.)],9)
        city.column(tiles,x,y,z+size,width,size*.55,[(1.48,0.),(.97,.11),(.43,.42),(.054,1.)],9)
        for height in [.84,.98]:
            city.column(amber,x,y,z+height*size,width,.008*size,[(1.26,0.),(1.26,1.)],9)
        for step in range(4):
            for angle in circle(7):
                p=polar(width*(1.22 if step==3 else 1.),angle,z+(.34+step*.194)*size)+[x,y,0.]
                city.box([amber,light][random.integers(2)],p,(width*.16,width*.14,width*.89),angle)
        city.box(light,(x,y,z+1.56*size),(.023,.023,.053))
    city.column(rock,x,y,-12.,scale,12.+z,[(2.36,0.),(1.92,.54),(1.37,.75),(.59,.94),(.43,1.)],28)
    for i,a in enumerate(circle(59)):
        radial=scale*random.uniform(.51,1.06)
        high=z-scale*(.22*(radial/scale-.63)+random.uniform(.016,.19))
        width=random.uniform(.09,.20)*scale
        cx=x+radial*sin(a)
        cy=y-radial*cos(a)
        city.column(rock,cx,cy,-8.,width,high+8.,[(1.54,0.),(1.,.68),(.82,.92),(.47,1.)],7)
        if i%3==0:
            turret(cx,cy,high-.38,width*1.24,.13)
    for road in range(3):
        count=44+road*17
        for a in circle(count):
            ratio=.71+.31*road+.23*sin(3*a+1.4)+random.uniform(-.05,.09)
            width=random.uniform(.07,.146)*scale
            level=z-scale*(.46*ratio-.135+.11*sin(4*a)+.088*sin(7*a))-.01*road+random.uniform(-.31,.57)
            center=polar(scale*ratio,a,level)+[x,y,0.]
            city.box(rock,center-[0.,0.,3.],(width,width,6.),a)
            city.column(tiles,*center,.73*width,.72*width,[(1.,0.),(.87,.18),(.018,1.)],4)
            for step in range(4):
                for dx in (-.34,-.127,.127,.34):
                    factor=random.uniform(.02,1.)
                    if factor<.36:
                        continue
                    position=center+polar(.506*width,a,-.142-step*.215)+[dx*width*cos(a),dx*width*sin(a),0.]
                    shade=light if factor>.83 else amber if factor>.50 else cold
                    city.box(shade,position,(.044,.021,.094),a)
    for angle in circle(55):
        height=.18*sin(3*angle+.79)+.072*sin(7*angle)
        radial=scale*(.66+height)
        altitude=z+.31*height
        center=polar(radial,angle,altitude)+[x,y,0.]
        size=.078*scale
        city.box(wall,center-(0.,0.,.45),(size,size,.92),angle)
        city.box(light,center,(size,.086,.027),angle)
        for dx in (-.31,0.,.31):
            position=center+polar(.515*size,angle,-.12)+[dx*size*cos(angle),dx*size*sin(angle),0.]
            city.box(amber,position,(.024,.021,.15),angle)
    city.column(stone,x,y,z-.42,.45*scale,.48,[(.94,0.),(1.,1.)],35)
    turret(x,y,z,scale*.70,.069)
    for index in range(29):
        angle=index*2.39996
        radial=scale*(.09+index*.017)
        x1=x+radial*sin(angle)
        y1=y+radial*cos(angle)
        size=scale*random.uniform(.18,.62)*(1.04-.023*index)
        turret(x1,y1,z-.17,size,random.uniform(.052,.102))
    for side in (-1,1):
        for index in range(5):
            x1=x+scale*side*(.28+.124*index)
            y1=y+scale*(.065+.047*index)
            size=scale*(.38+.058*sin(7*index+side)-.047*index)
            turret(x1,y1,z-.48,size,.096)
            if index<4:
                city.box(wall,(x1+scale*side*.062,y1,z+.12),(.14*scale,.17,1.25),.11)
                city.box(amber,(x1+scale*side*.062,y1,z+.74),(.14*scale,.18,.038),.11)

def landscape():
    mountain_range(134.,13.5,horizon,451)
    mountain_range(95.,8.2,foothills,265)
    mountain_range(63.,4.9,cliffs,217)
    random=np.random.default_rng(747)
    city=Buildings()
    for center,size in [((13.4,34.,4.01),5.9),((-22.,45.,1.9),3.7),((-24.,3.,3.),3.5),((15.,-27.,1.10),4.2)]:
        palace(city,random,center,size)
    aqueduct(city,(-1.2,39.),-.36,31,2.53,1.19)
    aqueduct(city,(8.55,23.),1.05,24,.98,.94)
    aqueduct(city,(24.3,31.),-.25,20,2.18,1.21)
    aqueduct(city,(3.81,28.),.41,11,1.48,1.32)
    aqueduct(city,(-20.,19.),1.66,29,1.05,1.08)
    aqueduct(city,(25.,-8.),1.48,31,.85,1.14)
    aqueduct(city,(-7.,-22.),-.29,34,.84,1.3)
    for index in range(1900):
        a=random.uniform(0,tau)
        distance=random.uniform(19.,56.)
        elevation=-4.86+1.25*sin(a*11)+.76*sin(19*a)+random.uniform(-.9,.86)+distance*.138
        point=polar(distance,a,elevation)
        size=random.uniform(.33,1.39)
        city.box(rock,point-[0.,0.,3.0],(size,size,6.),a)
        city.column(tiles,*point,.713*size,.43*size,[(1.,0.),(.041,1.)],4)
        for i in range(6):
            lit=point+polar(.505*size,a,-random.uniform(.072,.79))
            lit+=random.uniform(-.32,.32)*size*np.array([cos(a),sin(a),0.])
            city.box(amber,lit,(.057,.031,.10),a)
    city.finish()
    for index in range(3):
        a=random.uniform(0,tau,2900)
        distance=random.uniform(14.,54.,len(a))
        points=polar(distance,a,-4.5+1.48*np.sin(11*a)-index+random.normal(size=len(a))*.55+distance*.148)
        windows=spheres("Mountain lights",None,light if index==0 else amber,points,random.uniform(.012,.071,(len(a),1)),6)
        windows.visible_shadow=False

def atmosphere():
    mist=bpy.data.materials.new("Valley mist")
    mist.use_nodes=True
    tree=mist.node_tree
    nodes=tree.nodes
    links=tree.links
    nodes.remove(nodes['Principled BSDF'])
    coordinates=nodes.new('ShaderNodeNewGeometry')
    position=coordinates.outputs['Position']
    components=nodes.new('ShaderNodeSeparateXYZ')
    links.new(position,components.inputs[0])
    scale=nodes.new('ShaderNodeVectorMath')
    scale.operation='MULTIPLY'
    scale.inputs[1].default_value=(.052,.052,.28)
    links.new(position,scale.inputs[0])
    noise=nodes.new('ShaderNodeTexNoise')
    noise.inputs['Scale'].default_value=1.
    noise.inputs['Detail'].default_value=4.
    noise.inputs['Roughness'].default_value=.61
    links.new(scale.outputs[0],noise.inputs[0])
    def calculation(kind,left,right,clamp=False):
        node=nodes.new('ShaderNodeMath')
        node.operation=kind
        node.use_clamp=clamp
        links.new(left,node.inputs[0])
        if isinstance(right,float):
            node.inputs[1].default_value=right
        else:
            links.new(right,node.inputs[1])
        return node.outputs[0]
    clouds=calculation('MULTIPLY',calculation('SUBTRACT',noise.outputs[0],.37),3.2,True)
    heights=calculation('MULTIPLY',calculation('SUBTRACT',components.outputs[2],1.5),.125)
    heights=calculation('ADD',calculation('MULTIPLY',heights,-1.),.30,True)
    layer=calculation('MULTIPLY',clouds,heights)
    valley=calculation('ADD',calculation('MULTIPLY',layer,.086),.008)
    fog=nodes.new("ShaderNodeVolumePrincipled")
    fog.inputs["Color"].default_value=rgba("a2bdfb")
    fog.inputs["Density Attribute"].default_value=""
    fog.inputs["Emission Color"].default_value=rgba("485ea4")
    fog.inputs["Anisotropy"].default_value=.21
    links.new(valley,fog.inputs['Density'])
    links.new(calculation('MULTIPLY',valley,.58),fog.inputs['Emission Strength'])
    links.new(fog.outputs[0],nodes['Material Output'].inputs['Volume'])
    mist.cycles.volume_step_rate=2.2
    boundaries=np.array([[67.,-9.],[67.,16.],[7.,16.],[7.,-9.]])
    points=polar(boundaries[:,0,None],circle(80)[None,:],boundaries[:,1,None])
    polygons=np.array(grid_faces(5,80,True))%320
    mesh("Fog bank",None,mist,points,polygons.tolist(),False).display_type="WIRE"
