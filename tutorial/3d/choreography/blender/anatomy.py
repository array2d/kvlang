import numpy as np
from math import cos, sin, pi
from mathutils import Euler

def rotation(angles):
    return np.asarray(Euler(angles).to_matrix())

def waist(line):
    return .946 + .008 * line[33]


def skeleton(motion):
    torso=np.array([motion[6],motion[5],-.20*motion[24]])
    neck=np.array([-motion[8],motion[9],motion[7]])
    return torso,neck

finger_lengths = (.057, .063, .057, .046)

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

def arm_joints(line,side):
    torso,_=skeleton(line)
    shoulder=rotation((0.,0.,line[4]))@rotation(torso)
    swing,extension,flexion,fingers=arm_angles(line,side)
    upper=shoulder@rotation(swing)
    lower=upper@rotation(extension)
    hand=lower@rotation(flexion)
    root = line[1:4] + [0.,0.,waist(line)] + shoulder@[side*.148,0.,.24]
    elbow = root + upper@[0.,0.,-.229]
    wrist = elbow + lower@[0.,0.,-.208]
    return (root,elbow,wrist), hand, fingers


def fingertips(line,side):
    (_,_,wrist), hand, fingers = arm_joints(line,side)
    return np.array([wrist+hand@([side*(i-1.5)*.01335,0.,-.069]+rotation(fingers[i])@[side*(i-1.3)*.006,-.014,-size])
                     + [0,0,(.0071-.00052*i)*.67+.00095] for i,size in enumerate(finger_lengths[:2])])
