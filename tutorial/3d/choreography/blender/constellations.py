from geometry import *
from anatomy import fingertips
from bluebird import Bluebird

def glow(name,pigment,brightness):
    surface=material(name,pigment,.29,.21,brightness)
    surface.cycles.emission_sampling='NONE'
    return surface

embers=glow("Fire dust","ffb747",10.)
sparks=glow("Hot core","fff2ad",14.)
trail=glow("Gilt ribbon","ff8a20",5.)
mist=glow("Silvery mist","92d9ff",4.)
glass=glow("Stained glass","ff7820",5.)
iron=material("Filigree","b85616",.27,.84)

def interval(time,begin,end):
    t=np.clip((time-begin)/(end-begin),0.,1.)
    return t*t*(3-2*t)

def visibility(points,eyes):
    camera=np.asarray(scene.camera.location)
    axis=np.asarray(eyes)-camera
    rays=points-camera
    depth=np.sum(rays*axis,axis=1)/np.sum(axis*axis)
    projected=np.clip(depth,.20,1.)
    separation=length(rays-depth[:,None]*axis)[:,0]
    return interval(length(rays)[:,0],.43,.96)*interval(separation,.107*projected,.202*projected)

class Dust:
    def __init__(self,count,surface,resolution=6):
        self.model=spheres("Fireflies",None,surface,np.zeros((count,3)),1.,resolution)
        vertices=self.model.data.vertices
        self.initial=np.asarray([v.co[:] for v in vertices[:len(vertices)//count]])
        self.model.visible_shadow=False

    def pose(self,eyes,center,size):
        radius=size*visibility(center,eyes)
        update(self.model,center[:,None]+self.initial[None]*radius[:,None,None])

class Lamps:
    def __init__(self,number,sky,random):
        self.sky=sky
        self.number=number
        self.timing=random.random(number)
        self.drift=random.random(number)
        self.phase=random.uniform(0,tau,number)
        self.scale=random.uniform(.027,.060,number)
        self.radius=random.uniform(1.35,4.32,number)
        if sky:
            self.radius=random.uniform(6.,16.,number)
            self.scale*=1.73
        self.light=[]
        self.cage(iron,[(.05,-1.26),(.6,-.91),(.58,-.70),(.18,-.68)])
        self.cage(glass,[(.58,-.77),(.69,-.21),(.69,.50),(.52,.80)])
        self.cage(sparks,[(.54,-.73),(.61,-.60),(.48,-.57)])
        self.cage(iron,[(.77,.56),(.48,.78),(.11,1.15),(.01,1.30)])
        self.cage(embers,[(.78,.54),(.79,.62),(.65,.61)])
        for i in range(4):
            self.cage(iron,[(.061,-.70),(.056,.66)],(.67*sin(tau*i/4+pi/4),-.67*cos(tau*i/4+pi/4),0.))

    def cage(self,surface,profile,offset=(0,0,0)):
        levels=np.asarray(profile)
        initial=polar(levels[:,0:1],circle(4)[None,:]+pi/4,levels[:,1:2])+offset
        vertices=initial.reshape(-1,3)
        faces=np.asarray(grid_faces(len(levels),4,True))
        indices=(np.arange(self.number)[:,None,None]*len(vertices)+faces[None]).reshape(-1,4)
        lamp=mesh("Wish lantern",None,surface,np.tile(vertices,(self.number,1)),indices.tolist(),False)
        self.light.append((lamp,vertices))

    def pose(self,time):
        angle=self.phase+.096*time+.08*np.sin(self.phase+time*.68)
        if self.sky:
            z=-1.+self.drift*3.7+(time-5.-10*self.timing)*(.20+.24*self.drift)
            amplitude=interval(z,.15,.82)
            location=polar(self.radius,angle,z)
        else:
            elapsed=time-10.-self.timing*11.
            height=.093+np.maximum(0.,elapsed)*(.28+.12*self.drift)
            height+=.077*np.sin(angle+time*1.37)
            angle=1.50+self.timing*tau*2.4+time*.35+.055*np.sin(self.phase+time*1.37)
            radius=1.46+.66*self.drift+1.43*interval(height,.23,1.3)
            location=polar(radius,angle,height)
            amplitude=interval(elapsed,0.,.79)
        scale=(self.scale*amplitude)[:,None,None]
        sine=np.sin(angle*1.85)[:,None]
        cosine=np.cos(angle*1.85)[:,None]
        for item,initial in self.light:
            x,y,z=initial.T
            rotated=xyz(cosine*x+sine*y+.14*sine*z,cosine*y-sine*x+.10*cosine*z,z)
            update(item,location[:,None]+rotated*scale)

class WishingStar:
    def __init__(self,motion,hands,flight):
        self.span=place("First light",None)
        star("Enamel star",self.span,gold,(0.,0.,0.),.042)
        star("Star heart",self.span,sparks,(0.,-.006,0.),.033)
        self.glow=lamp("Starlight","POINT","ffad53",(0,0,0),0.,.076)
        self.path=[]
        for line,palm,route in zip(motion,hands,flight):
            time=line[0]
            center=route[8:11].copy()
            destination=palm+np.asarray([-.045,-.045,.022])
            center+=interval(time,3.06,4.12)*(destination-center)
            center+=interval(time,4.57,5.1)*(route[:3]+[line[1],line[2],0.]-center)
            self.path.append(center)
        self.path=np.asarray(self.path)
        random=np.random.default_rng(770)
        self.age=random.uniform(.0,16.,230)
        self.spread=random.normal(size=(len(self.age),3))*.045
        self.trace=Dust(len(self.age),embers,14)

    def pose(self,frame,eyes):
        time=frame/frame_rate
        fades=interval(time,1.,1.56)-interval(time,4.51,4.91)
        center=self.path[frame]
        scale=fades*(.70+.17*sin(9*time))
        self.span.location=center
        self.span.scale=(scale,)*3
        self.span.rotation_euler=(.18*sin(3*time),.42*time,.31*sin(6*time))
        self.glow.location=center
        self.glow.data.energy=.41*fades
        age=(self.age+time*18.24)%16
        key=np.maximum(0,frame-age*2)
        first=key.astype(int)
        trail=self.path[first]+(key-first)[:,None]*(self.path[np.minimum(first+1,len(self.path)-1)]-self.path[first])
        positions=trail+self.spread*(age[:,None]/22)
        self.trace.pose(eyes,positions,fades*.00255*np.sin(age*pi/16)**.62)

class Fire:
    def __init__(self,motion,feet,flight):
        fingers=np.array([[fingertips(line,side) for side in (-1,1)] for line in motion])
        self.hands=fingers.mean(axis=2)
        self.star=WishingStar(motion,self.hands[:,1],flight)
        random=np.random.default_rng(3881)
        self.sky=Lamps(340,True,random)
        self.lights=Lamps(64,False,random)
        self.glitter=Dust(1260,embers)
        self.orbit=random.uniform(0,tau,1260)
        self.altitude=random.random(1260)
        self.variation=random.random(1260)
        self.dust=Dust(760,mist)
        self.snow=xyz(random.uniform(-5,5,760),random.uniform(-5,5,760),random.uniform(.0,4.,760))
        self.size=random.random(760)
        with collection("Swallow"):
            self.bird=Bluebird(motion,flight,fingers[:,1])
        self.wind=Dust(384,mist)
        self.delay=random.uniform(0,1.,384)
        self.plume=random.normal(0.,1.,(len(self.delay),3))
        self.trails=[Dust(468,embers),Dust(468,sparks)]
        self.traces=random.uniform(0,1,(2,468))
        self.scatter=random.normal(0,1,(2,468,3))
        self.impacts=[(index/frame_rate,feet[index,i]) for index,i in np.argwhere(feet[:,:,5]>0)]
        self.water=Dust(225,sparks,16)
        self.direction=random.uniform(0,tau,225)
        self.splash=random.random(225)
        self.birth=random.random(225)
        self.comets=[Dust(440,embers) for _ in range(3)]
        self.spray=random.normal(0,1,(3,440,3))
        self.nebula=random.uniform(0,1,(3,440))
        self.flares=[]
        for index in range(3):
            self.flares.append([grid("Light trail",None,surface,np.zeros((122,2,3))) for surface in [embers,trail]])

    def pose(self,frame,motion,eyes):
        t=motion[0]
        self.star.pose(frame,eyes)
        self.bird.pose(frame)
        age=(self.delay+t*1.8)%1.
        clock=np.maximum(0.,frame-age*22)
        index=clock.astype(int)
        centers=self.bird.path[index]+(clock-index)[:,None]*(self.bird.path[index+1]-self.bird.path[index])
        centers+=self.plume*(.012+.058*age[:,None])
        centers[:,2]-=.11*age**2
        energy=interval(clock/frame_rate,4.66,4.93)*(1.-interval(t,22.10,22.94))
        self.wind.pose(eyes,centers,.0038*energy*np.sin(pi*age)**.72)
        self.sky.pose(t)
        self.lights.pose(t)
        a=self.orbit
        u=(self.altitude+t*(.18+.10*self.variation))%1.
        phase=a+.73*t+u*2.8
        trail=(.64+.36*u)*np.sin(2*phase+u*7)
        center=polar(.74+u*(1.04+1.74*self.variation)+.07*trail,phase,.10+u**1.17*2.18+.10*trail)
        center[:,:2]+=motion[1:3]*(1-u[:,None])
        size=.0062*np.sqrt(np.sin(pi*u))*(.56+.44*np.cos(5*t+self.variation*49))
        self.glitter.pose(eyes,center,size*min(1.,motion[26]*.76+.39*abs(motion[24]))*(1.-.77*motion[31]))
        flakes=self.snow+xyz(.22*np.sin(t+31*self.size),.24*np.cos(t*.4+11*self.size),.41*np.sin(t*.62+self.size*26))
        self.dust.pose(eyes,flakes,.0051*self.size*(.72+.28*np.sin(self.size*11+3*t)))
        for hand,cloud in enumerate(self.trails):
            age=(self.traces[hand]+t*1.344)%1.
            stamp=np.maximum(0.,frame-age*30.)
            before=stamp.astype(int)
            root=self.hands[before,hand]+(stamp-before)[:,None]*(self.hands[np.minimum(before+1,len(self.hands)-1),hand]-self.hands[before,hand])
            length=.029+.074*age
            position=root+length[:,None]*self.scatter[hand]
            position[:,2]-=.30*age**2
            weight=.54*abs(motion[24])+.43*motion[30]+.28*motion[27]
            cloud.pose(eyes,position,.0054*(1-age)**.83*weight*(1-interval(t,21.10,22.42)))
        centers=np.zeros((225,3))
        sizes=np.zeros(225)
        for index,(when,contact_point) in enumerate([(when,key) for when,key in self.impacts if 0<=t-when<.60][-3:]):
            select=slice(index*75,(index+1)*75)
            age=t-when
            distance=.042+age*(.56+1.14*self.birth[select])
            height=age*(.64+self.splash[select]*1.91)-4.90*age*age
            centers[select]=polar(distance,self.direction[select],height)+[*contact_point[:2],.003]
            sizes[select]=np.clip(height*100.,0.,1.)*self.birth[select]*.00328
        self.water.pose(eyes,centers,sizes)
        u=np.linspace(0,1,122)[:,None]
        pulse=interval(t,11.42,15.21)-interval(t,18.94,20.62)
        for index,strands in enumerate(self.flares):
            base=2*pi*index/3+t*.88+u*4.8
            life=(self.nebula[index]+.16*t)%1.
            orbit=2*pi*index/3+t*.88+life*4.8
            cloud=polar(.78+life*1.58,orbit,.197+.083*np.cos(orbit*1.65+t)+life**2*(1.77+index*.13))
            cloud[:,:2]+=motion[1:3]*(1-life[:,None])
            cloud+=self.spray[index]*(.012+.020*life[:,None])
            size=.0051*pulse**.84*np.sin(life*pi)**.64
            self.comets[index].pose(eyes,cloud,size)
            for number,item in enumerate(strands):
                angle=base+number*.045
                radius=.78+u*1.58+number*.026
                width=.0018*pulse*np.sin(u*pi)**.88*(.48+.52*np.cos(10*u+.21*t))
                z=.197+.083*np.cos(base*1.65+t)+u**2*(1.77+index*.13)+.035*number
                shape=polar(radius,angle,z)
                shape[:,:,:2]+=motion[1:3]*(1-u[:,:,None])
                width*=visibility(shape[:,0],eyes)[:,None]
                shape=np.repeat(shape,2,axis=1)
                shape[:,:,2]+=width*np.array([[-1.,1.]])
                update(item,shape)
