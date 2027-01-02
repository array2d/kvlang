from geometry import *

def silk(name,shade,sheen=.35):
    result = material(name,shade,.38,.07,Sheen_Weight=sheen,Sheen_Roughness=.36,Anisotropic=.30)
    tree = result.node_tree
    shader = tree.nodes['Principled BSDF']
    texture = tree.nodes.new('ShaderNodeTexNoise')
    texture.inputs['Scale'].default_value = 176.
    texture.inputs['Detail'].default_value = 2.
    texture.inputs['Roughness'].default_value = .63
    bump = tree.nodes.new('ShaderNodeBump')
    bump.inputs['Strength'].default_value=.17
    bump.inputs['Distance'].default_value=.00027
    tree.links.new(texture.outputs['Fac'],bump.inputs['Height'])
    tree.links.new(bump.outputs['Normal'],shader.inputs['Normal'])
    return result

ivory = silk("Dupion","fff3d7")
chiffon = silk("Shell","ffe6de")
blossom = silk("Blossom","f8bad1",.51)
shell = silk("Blush","ffd5ca",.45)
lilac = silk("Opal","d58fc1")
berry = silk("Velvet","a51e50",.48)
ribbon = silk("Swallow blue","15349b",.43)
indigo = silk("Mountain twilight","0b1952",.18)
dawn = silk("Indigo hills","172e7b",.21)
thread = material("Couching","ffbe58",.32,.71,.34)
lamplight = material("City lights","ffb847",.22,.34,.25)
skin = material("Apricot","ffc5a3",.51,0,0,Subsurface_Weight=.09,Subsurface_Scale=.004)

def shade(surface,power):
    surface.node_tree.nodes['Principled BSDF'].inputs['Emission Strength'].default_value=power

def petal_material(name,base):
    surface=silk(name,base,.30)
    surface['base']=base
    input_colour(surface)
    tree=surface.node_tree
    shader=tree.nodes['Principled BSDF']
    shader.inputs['Coat Weight'].default_value=.23
    shader.inputs['Transmission Weight'].default_value=.092
    shader.inputs['IOR'].default_value=1.31
    incidence=tree.nodes.new("ShaderNodeLayerWeight")
    incidence.inputs['Blend'].default_value=.34
    border=tree.nodes.new("ShaderNodeValToRGB")
    gradient=border.color_ramp
    gradient.elements[0].position=.03
    gradient.elements[0].color=rgba("1d0b14")
    gradient.elements[1].position=.814
    gradient.elements[1].color=rgba("ffe1a8")
    gradient.elements.new(.53).color=rgba("cc6458")
    tree.links.new(incidence.outputs['Facing'],border.inputs[0])
    tree.links.new(border.outputs['Color'],shader.inputs['Emission Color'])
    surface.cycles.emission_sampling='NONE'
    return surface

petal_rose=petal_material("Rose","ff91b1")
petal_peach=petal_material("Shell pink","ffcfb1")
petal_blush=petal_material("Blush","ffabc3")
gilt=material("Gold picot","ffd081",.21,.64,.47)
gilt.cycles.emission_sampling="NONE"
pearldust=material("Lily bells","fff1ce",.24,.19,.28)

class Gown:
    def __init__(self,root):
        self.weave=[]
        self.parent=root
        self.petticoat()
        self.embroidery()
        self.petals()
        self.bows()
        self.flowers()
        self.seedwork()
        self.coordinates=np.concatenate([panel.reshape(-1,4) for item,panel in self.weave])
        self.angle,self.level,self.height,self.thickness=self.coordinates.T
        row=np.clip(self.level*11,0,11)
        self.upper=np.minimum(np.floor(row).astype(int),10)
        self.blend=(row-self.upper)[:,None]
        self.pleats=(.035*np.sin(15*self.angle+.75*self.level)+.016*np.sin(23*self.angle-1.15*self.level)+
                     .010*np.sin(30*self.angle+1.5*self.level))
        self.compliance = np.clip(self.thickness/.113, -.95, 1.)
        self.bell=.106+.48*self.level**.78+.052*self.level-.097*self.level**4
        self.lift=.168*np.maximum(np.cos(self.angle),.0)**1.46*self.level**2.4
        self.base=.946-.861*self.level+self.lift+self.height

    def patch(self,name,surface,angle,level,depth,height=0.,loop=False):
        coordinates=np.stack(np.broadcast_arrays(angle,level,height,depth),axis=-1)
        panel=grid(name,self.parent,surface,coordinates[...,[0,1,2]],loop,True)
        self.weave.append((panel,coordinates))
        return panel

    def strips(self,name,surface,strokes,width,depth):
        panels=[]
        faces=[]
        base=0
        for stroke in strokes:
            s=np.asarray(stroke)
            x,t=s[:,0],s[:,1]
            delta=np.gradient(s[:,:2],axis=0)
            normal=unit(np.column_stack((-delta[:,1],.25*delta[:,0])))
            scale=s[:,2] if s.shape[1]==3 else np.ones(len(s))
            angle=x[:,None]+normal[:,0,None]*scale[:,None]*np.array([-2,2])*width
            level=t[:,None]+normal[:,1,None]*scale[:,None]*np.array([-1,1])*width
            offset=depth(angle,level) if callable(depth) else depth
            coords=np.stack(np.broadcast_arrays(angle,level,0.,offset),axis=-1)
            panels.append(coords.reshape(-1,4))
            indices=np.arange(len(x)*2).reshape(-1,2)+base
            faces.append(np.column_stack((indices[:-1,0],indices[1:,0],indices[1:,1],indices[:-1,1])))
            base+=len(x)*2
        coords=np.concatenate(panels)
        panel=mesh(name,self.parent,surface,coords[:,:3],np.concatenate(faces).tolist(),False)
        self.weave.append((panel,coords))

    def border(self,name,surface,angle,level,depth,weight=.003):
        self.patch(name,surface,angle,level+np.array([[-weight],[0.],[weight]]),
                   depth+np.array([[0.],[weight],[0.]]),loop=True)

    def petticoat(self):
        a=circle(288)[None,:]
        u=np.linspace(0,1,16)[:,None]
        for index,(height,colour_name) in enumerate([(1.,chiffon),(.957,lilac),(.942,blossom),(.916,shell)]):
            level=height+.012*np.cos(14*a+index*.89)+.011*np.sin(9*a+index*.6)
            fold=(.005+.012*u)*np.sin(38*a+index*.85)*u
            depth=-.091+.022*index+.43*fold+.003*np.sin(21*a-.5)*u
            self.patch("Petticoat",colour_name,a,.64+u*(level-.64),depth,loop=True)
            self.border("Organza selvedge",pearl,a,level,depth[-1:]+.001,.0017)
        a=circle(432)[None,:]
        bottom=.868+.018*np.cos(12*a)
        begin=sum(len(item.data.vertices) for item,_ in self.weave)
        skirt=self.patch("Night sky",indigo,a,.01+(bottom-.01)*np.linspace(0,1,48)[:,None],0.,loop=True)
        self.lining=slice(begin,begin+len(skirt.data.vertices))
        self.border("Gilt hem",thread,a,bottom,.003,.0036)
        self.border("Velvet piping",thread,a,bottom-.011,.002,.001)
        self.border("Scalloped seam",thread,a,.822+.012*np.cos(12*a),.002,.0012)

    def embroidery(self):
        random=np.random.default_rng(24)
        buildings,windows,trim=[],[],[]
        a=circle(576)[None,:]
        y=.696+.017*np.cos(16*a)+.014*np.sin(29*a)+.009*np.cos(47*a)
        u=np.linspace(0,1,10)[:,None]
        self.patch("Mountain ranges",dawn,a,y+(.816-y)*u,.0012,loop=True)
        self.border("Snow peaks",thread,a,y,.0025,.0014)
        for center in circle(6):
            def line(path):
                return np.asarray(path)+[center,0.]
            for side in [-1,1]:
                for tower in range(6):
                    x=side*(.011+tower*.019)
                    top=.696+.012*tower+.006*random.normal()
                    x0,x1=x-.008,x+.008
                    buildings.append(line([(x0,.791),(x0,top),(x,top-.026),(x1,top),(x1,.791)]))
                    windows.append(line([(x,top+.005),(x,top+.017)]))
                    trim.append(line([(x-.005,top-.002),(x,top-.018),(x+.005,top-.002)]))
                for index in range(6):
                    x=side*(.159+.061*index)
                    h=.771+.012*sin(index*.66)
                    t=np.linspace(-pi*.5,pi*.5,11)
                    arch=xyz(center+x+.026*np.sin(t),h-.025*np.cos(t),1.)[:,:2]
                    buildings.append(np.vstack(([center+x-.026,.812],arch,[center+x+.026,.812])))
                    windows.append(line([(x-.027,h-.028),(x+.027,h-.028)]))
                for k in range(3):
                    leaf=side*(.056+.042*k)
                    trim.append(smooth_path(line([[leaf-.036*side,.855-.007*k],[leaf,.840-.007*k],[leaf+.033*side,.842-.007*k]]),6))
                for j in range(23):
                    x=side*random.uniform(.126,.47)
                    h=random.uniform(.627,.72)
                    windows.append(line([[x,h],[x+.001,h+.003]]))
            for index in range(-2,3):
                x=index*.043
                top=.773+abs(index)*.005
                buildings.append(line([(x-.017,.813),(x-.017,top+.01),(x,top-.006),(x+.017,top+.01),(x+.017,.813)]))
                for off in [-.007,.0,.007]:
                    windows.append(line([(x+off,top+.006+abs(off)),(x+off,.810)]))
            for ray in circle(15):
                trim.append(line([[.297+.019*sin(ray),.66-.012*cos(ray)],[.297+.050*sin(ray),.66-.026*cos(ray)]]))
            t = np.linspace(0,tau,32)
            windows.append(np.stack((center+.297+.016*np.sin(t),.66-.009*np.cos(t)),axis=-1))
        self.strips("City filigree",thread,buildings,.0014,.0066)
        self.strips("Gilt leaves",gilt,trim,.0011,.0042)
        self.strips("City illuminations",lamplight,windows,.00155,.0082)

    def petals(self):
        a=circle(512)[None,:]
        u=np.linspace(0.,1.,30)[:,None]
        for level in range(5):
            phase=level*.65
            count=10-level%2*2
            point=.55-level*.103
            start=max(.0,point-.26)
            def edge(angle):
                scallop=(.5-.5*np.cos(count*angle+phase))**.48
                return point+.093*scallop+.029*np.sin(3*angle+phase)+.017*np.sin(2*angle-phase)
            def drape(angle,progress):
                scallop=(.5-.5*np.cos(count*angle+phase))**.48
                depth=.013+.023*level+.003*np.sin(19*angle+phase)+.006*scallop
                return depth+.006*np.sin(pi*progress)+progress**7*(.017+.005*np.sin(32*angle+phase))
            def mould(angle,height):
                return drape(angle,(height-start)/(edge(angle)-start))+.0034
            bottom=edge(a)
            height=start+(bottom-start)*u
            strain=drape(a,u)
            fabric=[petal_rose,petal_peach,petal_rose,petal_blush,petal_peach][level]
            petal=self.patch("Wild rose",fabric,a,height,strain,loop=True)
            fold=.13*(1+np.sin(19*a-2*u))-.08*np.cos(8*a+u*6)
            tones=fabric['base']
            ratio=(.28+.71*u+fold)[...,None]
            tint(petal,colour(tones)*ratio+colour("feedcc")*.21*u[...,None]**2)
            self.border("Goldwork",gilt,a,bottom,strain[-1:]+.0016,.00296)
            self.border("Silk piping",thread,a,bottom-.010,mould(a,bottom-.010),.00127)
            ivy,stitches=[],[]
            centers=(np.arange(count)*tau+pi-phase)/count
            for center in centers:
                y=edge(center)
                for side in [-1,1]:
                    def path(points):
                        return smooth_path([(center+side*x,y+z,r) for x,z,r in points],6)
                    ivy.append(path([(.0,-.017,1.),(.032,-.052,.82),(.085,-.068,.72),(.099,-.059,.67),(.079,-.06,.015)]))
                    ivy.append(path([(.0,-.016,.82),(.009,-.059,.57),(.005,-.091,.24),(.0,-.099,.03)]))
                    for index in range(3):
                        x=.014+index*.018
                        h=-.037-index*.010
                        ivy.append(path([(x,h,.06),(x+.005,h-.012,1.75),(x+.004,h-.026,.01)]))
                        ivy.append(path([(x,h,.06),(x+.022,h+.001,1.69),(x+.042,h-.001,.01)]))
                    for k in range(2):
                        h=-.039-k*.026
                        stitches.append(path([(.12+k*.036,h,.0),(.116+k*.036,h-.009,.93),(.112+k*.036,h-.021,.015)]))
                stitches.append(path([(.0,-.095,.01),(.0,-.108,1.24),(.0,-.12,.02)]))
            self.strips("Rose brocade",thread,ivy,.00213,mould)
            self.strips("Pearl thorns",gilt,stitches,.002,mould)
            buds=edge(centers)-.023
            self.beads(np.column_stack((centers,buds,np.zeros_like(buds),mould(centers,buds))),.00365,pearl)

    def bows(self):
        u=np.linspace(0,1,88)[:,None]
        a=np.linspace(-1,1,13)[None,:]
        for side in [-1,1]:
            theta=side*(.06+.99*u**.77+.12*np.sin(tau*u))
            width=.29-.16*u
            depth=.176-.113*u**1.54+.005*np.sin(u*13+.8)+.008*a**2
            t=.001+.604*u+.023*a*side*u
            self.patch("Brocade sash",berry,theta+a*width,t,depth)
            for boundary in [-1,1]:
                self.patch("Bow edge",thread,theta+width*boundary+np.array([[-.006,.006]]),
                           .001+.604*u+.023*boundary*side*u,depth[:,:1]+.002)

    def flowers(self):
        chain=[]
        positions=[]
        for a in circle(10):
            level=.55+.029*sin(3*a)+.017*sin(2*a)
            for sign in [-1,1]:
                chain.append(smooth_path([(a,level-.014),(a+sign*.066,level+.022),(a+sign*.10,level+.064)],8))
                for i in range(3):
                    x=a+sign*(.045+.045*i)
                    y=level+.059+.012*i
                    chain.append(smooth_path([(a+sign*.061,level+.018),(x,level+.036),(x,y)],6))
                    positions.append((x,y))
        self.strips("Lily stems",gilt,chain,.00173,.043)
        for a,t in positions:
            angle=circle(14)[None,:]
            u=np.linspace(0,1,7)[:,None]
            size=.008*np.sin(u*pi*.68)+.005*u**5
            self.patch("Lily of the valley",pearldust,a+2.14*size*np.sin(angle),t+u*.023+.002*np.sin(5*angle)*u**5,
                       .043-size*np.cos(angle),loop=True)

    def seedwork(self):
        for level in range(5):
            a=circle(234)
            phase=level*.65
            scallop=(.5-.5*np.cos((10-level%2*2)*a+phase))**.46
            t=.55-level*.103+.093*scallop+.029*np.sin(3*a+phase)+.017*np.sin(2*a-phase)
            depth=.013+.023*level+.003*np.sin(19*a+phase)+.006*scallop+.017+.005*np.sin(32*a+phase)
            coords=np.column_stack((a,t,np.zeros_like(a),depth+.003))
            self.beads(coords,.00188,pearl)
        a=circle(12)
        coords=np.column_stack((a,np.full_like(a,.646),np.zeros_like(a),np.full_like(a,.041)))
        self.beads(coords,.0042,glint)
        a=circle(288)
        for index in range(2):
            t=[1.,.942][index]+.012*np.cos(14*a+2*index*.89)+.011*np.sin(9*a+index*1.2)
            depth=-.091+.044*index+.43*.017*np.sin(38*a+index*1.7)+.003*np.sin(21*a-.5)
            self.beads(np.column_stack((a,t,np.zeros_like(a),depth+.001)),.002,thread)
        for sign in [-1,1]:
            u=np.linspace(.12,.89,80)
            theta=sign*(.06+.99*u**.77+.12*np.sin(tau*u))
            depth=.176-.113*u**1.54+.005*np.sin(u*13+.8)+.003
            self.patch("Brocade line",thread,theta[:,None]+np.array([[-.004,.004]]),.001+.604*u[:,None],depth[:,None])
            for j in range(4,76,6):
                direction=1 if j%4==0 else -1
                pos=smooth_path([(theta[j],.001+.604*u[j],.02),(theta[j]+.043*direction,.012+.604*u[j],1.),
                          (theta[j]+.071*direction,.032+.604*u[j],.05)],4)
                self.patch("Bay leaves",thread,pos[:,0,None]+pos[:,2,None]*np.array([[-.014,.014]]),pos[:,1,None],depth[j]+.002)

    def beads(self,coords,size,surface):
        count=len(coords)
        items=spheres("Seedwork",self.parent,surface,np.zeros((count,3)),size,6)
        offsets=np.array([point.co[:] for point in items.data.vertices]).reshape(count,24,3)
        offset_x=offsets[:,:,0]/(.110+.46*coords[:,1,None])
        z=offsets[:,:,2]
        depth=offsets[:,:,1]
        self.weave.append((items,coords[:,None]+np.stack((offset_x,0.*z,z,depth),axis=2)))

    def press(self,points,joint):
        radius=np.linalg.norm(joint[:2])
        lining=points[self.lining]
        distance=lining-joint
        clearance=radius+.063-np.linalg.norm(lining[:,:2],axis=1)
        compression=np.max(clearance-3.5*np.sum(distance**2,axis=1))
        if compression>0.:
            falloff=np.maximum(0.,1.-np.sum((points-joint)**2,axis=1)/.183)
            points[:,:2]+=(compression*falloff**2)[:,None]*(joint[:2]/radius)

    def pose(self,motion,rings,joints):
        local = rings[self.upper]*(1-self.blend)+rings[self.upper+1]*self.blend
        twist,flare,sweep,billow,twirl,flutter = local.T
        time=motion[0]
        phase=self.angle+twist+self.compliance*twirl
        sway=np.sin(phase*3-3.5*time)*self.level**2
        offset=.009*sway+.011*np.sin(6*phase+time*4)*self.level+.005*np.sin(17*self.angle+7*self.level+time*4.42)*self.level
        spacing=self.thickness*(.045+.95*np.minimum(1.,self.level*5)**.78)
        radius=self.bell+.83*spacing+self.pleats*self.level+flare+offset
        position=self.base+.36*spacing+.54*flare+billow+.75*offset+.017*sway+.54*flare**2
        position+=self.level*.013*np.sin(8*self.angle+11*self.level-3*time)*motion[24]
        wave=np.sin(4*phase+6.4*time+9*self.level)
        flutter=flutter+.027*wave*self.level*(.28+abs(motion[24]))
        position+=flutter*self.compliance
        radius+=.44*self.compliance*flutter+.50*abs(billow)
        position=np.maximum(.024-motion[3],position)
        coordinates=xyz(radius*np.sin(phase)+sweep*cos(motion[4]),-radius*.94*np.cos(phase)-sweep*sin(motion[4]),position)
        for joint in joints:
            self.press(coordinates,joint)
        start=0
        for item,panel in self.weave:
            end=start+len(item.data.vertices)
            update(item,coordinates[start:end])
            start=end
        shine=motion[28]
        shade(gilt,.19+.43*abs(motion[24])+.64*motion[27]+3.8*shine)
        shade(pearldust,.29+1.81*shine)
        shade(thread,.22+1.31*shine)
        for silk in (petal_rose,petal_peach,petal_blush):
            shade(silk,.063+1.02*shine)
        shade(lamplight,.12+1.85*motion[26]+5.2*np.exp(-((time-11.62)/.42)**2))
