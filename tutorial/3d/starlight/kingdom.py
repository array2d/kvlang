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

def terrace():
    garden=Buildings()
    for size,depth,z,pigment in [(4.59,.18,-.028,stone),(4.635,.13,-.01,marble),(4.7,.23,-.06,balcony)]:
        lathe("Terrace",None,pigment,[(size-.035,-depth),(size,-.015),(size,z),(size-.028,z+.004),(size-.054,z+.004)],2,192)
    for radius,z,weight,pigment in [(4.57,.001,.006,gold),(4.62,.001,.009,amber),(4.68,.0,.012,gold),
                                    (4.71,.039,.048,marble),(4.71,.090,.017,antique),
                                    (4.71,.461,.026,stone),(4.71,.492,.017,antique),(4.71,.520,.039,marble),(4.71,.557,.005,amber)]:
        oval("Balustrade",None,pigment,radius,radius,z,weight)
    for index,angle in enumerate(circle(144)):
        x,y,z=polar(4.71,angle,0.)
        if index%9==0:
            garden.column(balcony,x,y,0.,.146,.617,[(1.,0.),(1.,.20),(.78,.23),(.78,.90),(1.,.93),(1.,1.)],8)
            garden.column(gold,x,y,.594,.156,.054,[(1.,0.),(1.,.4),(.83,.92)],8)
            garden.column(stone,x,y,.641,.107,.050,[(1.,0.),(.57,1.)],8)
            jewel("Capstone",None,gold,(x,y,.734),.073,20)
            garden.column(amber,x,y,.690,.076,.013,[(1.,0.),(1.,1.)],12)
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
    for count,factor,pigment in [(5600,.17,cold),(390,.21,light)]:
        z=random.uniform(.02,.98,count)
        distance=215*random.uniform(.8,1.,count)
        locations=polar(np.sqrt(1-z*z)*distance,random.uniform(0,tau,count),distance*z)
        stars=spheres("Evening constellations",None,pigment,locations,random.uniform(.15,1.,(count,1))**2*factor,6)
        stars.visible_shadow=False
    phase=np.linspace(-2.55,2.55,128)
    crescent=xyz(6.0*np.sin(phase),0.,-6.0*np.cos(phase))
    moon=arc("Crescent moon",None,light,[np.column_stack((crescent,.012+np.cos(phase/2.55*pi*.5)**1.08))],1.04,5)
    moon.location=(-61,152,33)
    moon.rotation_euler=(.14,.88,-.24)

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
    city.column(rock,x,y,-12.,scale,12.+z,[(1.74,0.),(1.89,.42),(1.09,.80),(.81,1.)],28)
    for distance in [1.13,1.31]:
        for a in circle(59):
            alt=z-random.uniform(.49,1.36)-(distance-1.06)*9.
            position=polar(distance*scale,a,alt)+[x,y,0.]
            city.box(rock,position-[0,0,3.],(.86,.97,6.),a)
            city.column(tiles,*position,.65,.57,[(1.,0.),(.6,.4),(.13,1.)],4)
            for row in [.16,.4,.66]:
                for dx in [-.2,.0,.2]:
                    center=position+polar(.491,a,-row)+[dx*cos(a),dx*sin(a),0.]
                    city.box(amber,center,(.076,.033,.124),a)
    for i,a in enumerate(circle(43)):
        radial=scale*random.uniform(.66,1.04)
        high=z+random.uniform(-1.2,.04)
        width=random.uniform(.09,.24)*scale
        cx=x+radial*sin(a)
        cy=y+radial*cos(a)
        city.column(rock,cx,cy,-8.,width,high+8.,[(1.54,0.),(.91,.66),(.72,.93),(.42,1.)],7)
        for j in range(4):
            b=a+random.uniform(-.17,.17)
            position=(cx+sin(b)*width,cy+cos(b)*width,high-random.uniform(.06,1.1))
            city.box(amber,position,(.073,.039,.045),b)
    city.column(stone,x,y,z-.21,.83*scale,.25,[(.97,0.),(1.,1.)],48)
    turret(x,y,z,scale*.71,.069)
    for number in range(39):
        angle=number*2.39996
        radial=scale*(.10+number*.014)
        x1=x+radial*sin(angle)
        y1=y+radial*cos(angle)
        size=scale*random.uniform(.18,.62)*(1.04-.018*number)
        turret(x1,y1,z,size,random.uniform(.052,.102))
    for angle in circle(40):
        p=polar(.80*scale,angle,z+.044*scale)+[x,y,0.]
        city.box(wall,p,(.141*scale,.039*scale,.099*scale),angle)
        for floor in [-.02,.015]:
            for off in [-.050,-.016,.018,.052]:
                position=p+scale*np.array([off*cos(angle)+.023*sin(angle),off*sin(angle)-.023*cos(angle),floor])
                city.box([amber,light][random.integers(2)],position,(.008*scale,.007*scale,.017*scale),angle)
        if sin(10*angle)>.83:
            turret(p[0],p[1],z,scale*.135,.146)

def landscape():
    mountain_range(134.,13.5,horizon,451)
    mountain_range(95.,8.2,foothills,265)
    mountain_range(63.,4.9,cliffs,217)
    random=np.random.default_rng(747)
    city=Buildings()
    for center,size in [((13.4,34.,4.01),5.9),((-22.,45.,1.9),3.7),((-24.,3.,3.),3.5),((15.,-27.,1.10),4.2)]:
        palace(city,random,center,size)
    aqueduct(city,(-1.2,39.),-.36,31,2.53,1.19)
    aqueduct(city,(8.55,23.),1.05,24,.66,.94)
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
        for i in range(4):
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
    mesh("Fog bank",None,mist,points,polygons.tolist(),False)
