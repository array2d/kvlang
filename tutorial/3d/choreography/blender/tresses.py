from hairstyle import *
from costume import ribbon, thread, shade
from anatomy import arm_joints, skeleton, rotation, waist

def guide_frames(motion,angles,layer,particles):
    chest,gaze=skeleton(motion)
    body=rotation((0.,0.,motion[4]))
    ribs=body@rotation(chest)
    head=ribs@rotation(gaze)
    center=motion[1:4]+np.array([0.,0.,waist(motion)])
    shoulders=center+ribs @ [0.,0.,.236]
    skull=center+ribs@[0.,0.,.347]+head@[0.,-.014,.087]
    x=(.094+.010*layer)*np.sin(angles)
    y=(.090+.016*layer)*np.cos(angles)
    base=xyz(x,y,.015+.012*layer-.023*np.cos(angles))
    base[-2:]=[[-.127,-.031,-.003],[.127,-.031,-.003]]
    roots=base@head.T+skull
    u=np.linspace(0,1,particles)[None,:]
    spin=motion[24]
    distance=.621+.070*np.sin(angles*4.5)+.102*layer+.101*np.cos(angles*27+layer*8)+.029*np.sin(angles*81.7)
    distance[-2:]=[.618,.661]
    spread=.174+.152*abs(spin)+.019*layer
    a=angles[:,None]+.7*spin*u+.095*np.sin(8*u+motion[0]*2.)
    radius=spread[:,None]*np.sin(u*1.84)+.016*np.sin(pi*u*3+angles[:,None]*6.)
    ends=xyz(radius*np.sin(a),radius*np.cos(a)+.079*u,-distance[:,None]*u+.14*spin**2*u**2)
    drift=body@np.asarray([0.,1.,.0])
    breeze=xyz(motion[22],motion[23],.26*sin(4*motion[0]))*.080
    behind=xyz((.284+.046*layer+.233*abs(spin))*np.sin(angles),(.234+.052*layer)*np.cos(angles)+.129,-distance)@body.T+skull
    trailing=behind-roots-ends[:,-1]@body.T
    goal=roots[:,None]+ends@body.T+u[:,:,None]**1.35*trailing[:,None]
    goal+=u[:,:,None]**1.68*(breeze+.151*spin**2*drift+[0,0,.339*spin**2])
    goal+=u[:,:,None]**1.92*.218*spin*body[:,0]
    flight=motion[28]
    wings=xyz(.15*np.sin(angles*1.45),.039+.035*np.cos(angles*2.),.12+.051*np.cos(angles*3))
    goal+=u[:,:,None]**1.21*flight*(wings@body.T)[:,None]
    goal+=(ends@head.T-ends@body.T)*(1.-u[:,:,None])**3
    separation = .083 + .049*np.sin(8*u+3*motion[0])
    goal[-2:] += u[...,None]**.93 * xyz(np.array([[-1],[1]])*separation,.13+.052*np.sin(pi*u),.045) @ body.T
    goal[:,0]=roots
    pivots=[skull,shoulders,shoulders+ribs@[-.145,0,0],shoulders+ribs@[.145,0,0],center+ribs@[0,0,.116],center]
    for side in (-1,1):
        (shoulder,elbow,wrist),_,_ = arm_joints(motion,side)
        for start,end in ((shoulder,elbow),(elbow,wrist)):
            pivots.extend(start + step*(end-start) for step in (.25,.5,.75,1.))
    return goal,np.array(pivots)

def solve(motion,angles,layer,particles):
    shapes=[guide_frames(line,angles,layer,particles) for line in motion]
    positions=shapes[0][0].copy()
    velocity=np.zeros_like(positions)
    rest=length(np.diff(positions,axis=1))*.99
    rest=np.maximum(rest,.030)
    stiffness=np.linspace(1090,64,particles)[None,:,None]*(1.+.246*np.cos(angles*21))[:,None,None]
    damping=np.linspace(.861,.939,particles)[None,:,None]
    radii=np.array([.124,.141,.099,.099,.147,.179]+[.105,.108,.098,.076,.088,.087,.078,.071]*2)
    output=[]
    for index in range(-frame_rate,len(motion)):
        previous,obstacles=shapes[max(0,index-1)]
        target,centers=shapes[max(0,index)]
        for step in range(1,3):
            current=previous+(target-previous)*(step/2)
            scene_centers=obstacles+(centers-obstacles)*(step/2)
            old=positions.copy()
            velocity+=((current-positions)*stiffness-[0.,0.,2.65])/96
            velocity*=damping
            positions+=velocity/96
            for iteration in range(5):
                positions[:,0]=current[:,0]
                for initial in [0,1]:
                    first=positions[:,initial:-1:2]
                    second=positions[:,initial+1::2]
                    difference=second-first
                    change=difference*(1-rest[:,initial::2]/length(difference))*.47
                    first+=change
                    second-=change
                if iteration in (1,4):
                    offset=positions[:,1:,None]-scene_centers
                    distances=length(offset)[...,0]
                    overlap=np.minimum(0.,distances-radii)
                    deepest=np.argmin(overlap,axis=2)
                    key=np.ogrid[:positions.shape[0],:particles-1]
                    cursor=(*key,deepest)
                    positions[:,1:]-=offset[cursor]*(overlap[cursor]/distances[cursor])[...,None]
                    clear_skirt(positions[:,1:],.046,scene_centers[5])
            positions[:,0]=current[:,0]
            velocity=(positions-old)*96
        if index>=0:
            output.append(positions.copy())
    return np.asarray(output)

def refine(path):
    knots=np.concatenate((path[:,:1],path,path[:,-1:]),axis=1)
    a,b,c,d=knots[:,:-3],knots[:,1:-2],knots[:,2:-1],knots[:,3:]
    t=np.arange(4)[None,None,:,None]/4
    curves=b[:,:,None]+.5*t*((c-a)[:,:,None]+t*((2*a-5*b+4*c-d)[:,:,None]+t*(3*(b-c)+d-a)[:,:,None]))
    return np.concatenate((curves.reshape(len(path),-1,3),path[:,-1:]),axis=1)

def clear_sleeves(points,thickness,motion):
    for side in (-1,1):
        (shoulder,elbow,wrist),_,_ = arm_joints(motion,side)
        for start,end,radius in ((shoulder,elbow,.087),(elbow,wrist,.066)):
            segment=end-start
            factor=np.clip((points-start)@segment/(segment@segment),0.,1.)
            delta=points-start-factor[...,None]*segment
            distance=length(delta)
            depth=np.maximum(.0,radius+thickness[...,None]+.003-distance)
            points+=delta*(depth/distance)


def transported_axes(tangents, first):
    across=np.empty_like(tangents)
    axis=first
    previous=np.array([.0,.0,-1.])
    for index,direction in enumerate(tangents.swapaxes(0,1)):
        bend=direction+previous
        axis=unit(axis-bend*(axis*direction).sum(1,keepdims=True)/(1.+(previous*direction).sum(1,keepdims=True)))
        across[:,index]=axis
        previous=direction
    return across,unit(np.cross(across,tangents))


def clear_skirt(points,radius,waist_position):
    local=points-waist_position
    descent=np.maximum(0.,.026-local[...,2])
    width=.159+.79*descent**.77
    falloff=np.clip((.168-local[...,2])/.19,0.,1.)
    lateral=local[...,:2]
    limit=length(lateral)
    extension=np.maximum(.0,width+radius-limit[...,0])*falloff
    points[...,:2]+=lateral*(extension[...,None]/limit)


def tangent_field(paths):
    smoothed=paths.copy()
    for step in range(5):
        smoothed[:,:,1:-1]=.5*smoothed[:,:,1:-1]+.25*(smoothed[:,:,:-2]+smoothed[:,:,2:])
    delta=np.diff(smoothed,axis=2)
    guides=smoothed[:,:,8:]-smoothed[:,:,:-8]
    balanced=.42*delta+.58*np.pad(guides,((0,0),(0,0),(4,3),(0,0)),mode='edge')/8.
    tangent=np.concatenate((balanced[:,:,:1],balanced),axis=2)
    direction=unit(tangent)
    for iteration in range(8):
        midpoints=unit(direction[1:]+direction[:-1])
        direction[1:-1]=unit(midpoints[1:]+midpoints[:-1])
    return direction


def orient(paths,angles):
    tangent=tangent_field(paths)
    across=np.empty_like(tangent)
    axis=xyz(np.cos(angles),-np.sin(angles),0.)
    across[0],_=transported_axes(tangent[0],axis)
    for index in range(1,len(paths)):
        last=across[index-1]
        current=tangent[index]
        previous=tangent[index-1]
        bend=previous+current
        move=last-bend*((last*current).sum(2,keepdims=True)/(1.+(previous*current).sum(2,keepdims=True)))
        move[:,1:-1]+=.25*(move[:,2:]+move[:,:-2]-2*move[:,1:-1])
        across[index]=unit(move-current*(move*current).sum(2,keepdims=True))
    return tangent,across


def settle(paths):
    for iteration in range(3):
        paths[1:-1,:,1:]=.5*paths[1:-1,:,1:]+.25*(paths[:-2,:,1:]+paths[2:,:,1:])
    return paths


def ribbon_width(points,handed,angle):
    u=np.linspace(0,1,points.shape[0])[:,None]
    across=np.asarray([cos(angle),sin(angle),0.])
    tangent=unit(np.gradient(points,axis=0))
    axes,normals=transported_axes(tangent[None],across[None])
    other,facing=axes[0],-normals[0]
    wave=handed*(.5+.85*np.sin(u*7+angle)+.40*np.sin(u*13))
    return (np.cos(wave)*other+np.sin(wave)*facing)*(.67+.33*np.sin(pi*u))


def hair_material(name,shade,roughness):
    result=bpy.data.materials.new(name)
    result.diffuse_color=rgba(shade)
    result.use_nodes=True
    nodes=result.node_tree.nodes
    nodes.remove(nodes["Principled BSDF"])
    strand=nodes.new("ShaderNodeBsdfHairPrincipled")
    strand.parametrization="COLOR"
    strand.inputs["Color"].default_value=result.diffuse_color
    strand.inputs["Roughness"].default_value=roughness
    strand.inputs["Radial Roughness"].default_value=.46
    strand.inputs["Random Roughness"].default_value=.18
    result.node_tree.links.new(strand.outputs[0],nodes["Material Output"].inputs["Surface"])
    return result


class Tresses:
    def __init__(self,motion):
        self.motion=motion
        self.count=42
        random=np.random.default_rng(424)
        layer=np.repeat(np.arange(2),self.count//2)
        self.angles=np.tile(np.linspace(-1.49,1.49,self.count//2),2)
        self.angles+=random.uniform(-.062,.062,self.count)
        self.controls=settle(solve(motion,np.append(self.angles,[-1.53,1.53]),np.append(layer,[1,1]),12))
        self.phase=random.uniform(0,tau,(self.count,1))
        self.wave=random.uniform(6,10,(self.count,1))
        self.thickness=random.uniform(.009,.023,(self.count,1))
        self.t=np.linspace(0,1,45)[None,:]
        self.objects=[]
        self.hairs=341
        angles=random.uniform(0,tau,(self.count,self.hairs,1))
        lengthwise=self.t[:,None]
        self.fibres=angles+lengthwise*random.uniform(-.42,.42,angles.shape)+.06*np.sin(16*lengthwise+angles*22)
        feather=random.uniform(.008,.093,angles.shape)+random.random(angles.shape)**7*1.25
        self.splay=(.001+.018*random.random(angles.shape)+.047*random.random(angles.shape)**9)*lengthwise**2.35
        self.overhang=random.normal(.024,.032,angles.shape)[...,None]*lengthwise[...,None]**3.2
        self.stroke=random.uniform(.000065,.000131,angles.shape)*np.maximum(.018,1-lengthwise**4.6)
        self.permutation=random.permutation(self.hairs)
        self.flutter=angles*3.0+lengthwise*random.uniform(7.,12.,angles.shape)
        self.frequency=random.uniform(5.7,9.3,(self.count,1,1))
        spread=1.+np.sin(pi*lengthwise)**1.6*random.uniform(.12,.58,angles.shape)
        self.radial_scale=spread*(1.005+feather*(.21+np.sin(pi*lengthwise)))
        self.splay*=spread
        self.overhang*=spread[...,None]
        self.silk=[]
        self.filaments=[hair_material("Amber satin","c8884b",.34),umber,honey]
        self.sunlight=material("Halo strands","ffdb85",.28,.17,.50,Anisotropic=.42)
        self.sunlight.cycles.emission_sampling='NONE'
        self.size=self.thickness*(1-self.t**1.78)**1.48+.000038
        self.paths=settle(np.stack([self.arrange(i) for i in range(len(motion))]))
        self.tangents,self.axes=orient(self.paths,self.angles-motion[0,4])
        self.pose(0)

    def arrange(self,index):
        position=refine(self.controls[index][:-2])
        a=self.angles[:,None]-self.motion[index,4]
        outer=xyz(np.sin(a),np.cos(a),0.)
        side=xyz(np.cos(a),-np.sin(a),0.)
        theta=self.t*self.wave+self.phase+index*.0175
        width=.005+.017*self.t
        shaping=np.sin(self.t*6.45+self.angles[:,None]*2.9+self.motion[index,0]*.98)
        spiral=-.076*np.sin(self.t*7.35+self.angles[:,None]*.6+.010*index)*self.t**2
        position+=spiral[...,None]*side
        position+=.046*(self.t**1.56*shaping)[...,None]*outer
        position+=(width*(self.t**.45)*np.cos(theta))[...,None]*outer
        position+=(width*(self.t**.4)*np.sin(theta))[...,None]*side
        curl=self.t**3
        lean=np.sin(self.angles[:,None]*2.+self.t*9+index*.022)
        ripple=.036*curl*np.sin(self.t*24+self.phase+index*.019)
        position+=(curl*(.107*self.motion[index,24]+.086*lean))[...,None]*rotation((0,0,self.motion[index,4]))[:,0]
        position+=ripple[...,None]*(side+.43*outer)
        position[...,2]+=.062*curl*np.cos(self.t*12+self.phase+index*.018)
        bounce = self.motion[index,28]*.071*np.sin(13*self.t+self.phase+index*.033)
        position+=curl[...,None]*bounce[...,None]*side
        clear_skirt(position,self.size,self.motion[index,1:4]+[0.,0.,.946])
        clear_sleeves(position,self.size+.006,self.motion[index])
        for iteration in range(4):
            position[:,1:-1]=.50*position[:,1:-1]+.25*(position[:,2:]+position[:,:-2])
        return position

    def pose(self,index):
        shade(self.sunlight,1.26+4.6*self.motion[index,28]+.61*self.motion[index,32])
        position=self.paths[index].copy()
        size=self.size
        clear_sleeves(position,size,self.motion[index])
        tangent,across=self.tangents[index],self.axes[index]
        normal=np.cross(across,tangent)
        def surface(angle,distance,offset=0.):
            radius=(size[:,None,:]*distance+offset)[...,None]
            return position[:,None,:,:]+radius*(np.cos(angle)[...,None]*across[:,None]+.78*np.sin(angle)[...,None]*normal[:,None])
        curls=surface(circle(16)[None,:,None],1.).transpose(0,2,1,3)
        phase=self.frequency*self.motion[index,0]
        response=.36+.21*abs(self.motion[index,24])
        lift=self.splay*(1.+response*np.sin(self.flutter-phase))
        strands=surface(self.fibres,self.radial_scale,lift)
        strands+=self.overhang*tangent[:,None]
        if not self.objects:
            self.objects=[grid("Curls",None,[honey,wheat,umber,honey][i%4],curl,True,True) for i,curl in enumerate(curls)]
            self.details=[]
            for surface,subset in zip([self.sunlight,pollen,*self.filaments],np.split(self.permutation,[11,47,191,260])):
                fibres=strands[:,subset].reshape(-1,len(self.t[0]),3)
                widths=self.stroke[:,subset].reshape(-1,len(self.t[0]))
                self.details.append((filaments("Flowing strands",None,surface,fibres,widths),subset))
        else:
            for item,points in zip(self.objects,curls):
                update(item,points)
            for item,subset in self.details:
                update(item,strands[:,subset])
        surfaces=[]
        for hand,guide in zip([-1,1],refine(self.controls[index][-2:])):
            position=guide.copy()
            clear_skirt(position,.027,self.motion[index,1:4]+[0.,0.,.946])
            width=ribbon_width(position,hand,self.motion[index,4])
            for material,offset in [(ribbon,np.linspace(-.022,.022,9)),(thread,np.array([.022,.024])),
                                    (thread,np.array([-.024,-.022]))]:
                surfaces.append((material,position[:,None]+width[:,None]*offset[None,:,None]))
            cross=unit(width)
            tangent=unit(np.gradient(position,axis=0))
            normal=unit(np.cross(cross,tangent))
            for point in [14,22,30,38]:
                phase=circle(10)
                extent=np.where(np.arange(10)%2==0,.012,.0055)
                edge=position[point]+(extent*np.sin(phase))[:,None]*cross[point]+(extent*np.cos(phase))[:,None]*tangent[point]
                tip=position[point]+.0026*normal[point]
                panel=np.stack((np.broadcast_to(tip,(11,3)),edge[np.arange(11)%10]+.00072*normal[point]))
                surfaces.append((glint,panel))
        if not self.silk:
            self.silk=[grid("Streamers",None,material,points) for material,points in surfaces]
        else:
            for item,(material,points) in zip(self.silk,surfaces):
                update(item,points)
