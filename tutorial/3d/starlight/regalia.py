from geometry import *

def filigree(parent,surface,position,scale,rotation=0):
    motif = place("Leaves",parent,position=position)
    motif.rotation_euler[1]=rotation
    motif.scale = (scale,)*3
    for side in [-1,1]:
        sweep("Scroll",motif,surface,[(0,0,0,1.1),(side*.14,0,.47,1),(side*.39,0,.59,.94),
                                   (side*.52,0,.49,.82),(side*.45,0,.39,.5),(side*.395,0,.44,.02)],.031)
        for level in (0.,.23,.48):
            sweep("Leaf",motif,surface,[(0,-.01,level+.08,.10),(side*.13,-.012,level+.29,1.),
                                      (side*.22,-.01,level+.36,.01)],.059)
    sweep("Stem",motif,surface,[(0,0,0,.76),(0,0,.7,.52),(0,0,.92,1.5),(0,0,1.,.05)],.032)
    return motif

def crown(parent):
    circlet = place("Crescent coronet",parent,position=(0,0,.114))
    circlet.rotation_euler[0] = -.065
    oval("Circlet",circlet,gold,.095,.102,0,.003)
    oval("Circlet",circlet,gold,.095,.102,.006,.00165)
    angles = circle(64)
    spheres("Seed pearls",circlet,pearl,xyz(.095*np.sin(angles),-.102*np.cos(angles),.0035),.00153,10)
    jewel("Gold bezel",circlet,gold,(0,-.104,.033),(.019,.009,.024))
    jewel("Cut sapphire",circlet,sapphire,(0,-.108,.033),(.015,.009,.019),14,False)
    jewel("Spark",circlet,glint,(-.004,-.116,.039),.0019,12)
    jewel("North star",circlet,gold,(0,-.105,.057),.0048)
    jewel("Star pendant",circlet,pearl,(0,-.106,.004),.0047)
    for side in (-1,1):
        def mirrored(points,radius):
            sweep("Coronet",circlet,gold,[(side*x,y,z) for x,y,z in points],radius)
        mirrored([(0,-.105,.06),(.018,-.106,.038),(.040,-.096,.028),(.060,-.08,.029),(.077,-.065,.05)],.0022)
        mirrored([(.003,-.106,.006),(.024,-.1,.018),(.038,-.096,.038),(.047,-.092,.020),(.068,-.076,.003)],.00165)
        mirrored([(.074,-.065,.002),(.077,-.066,.045),(.084,-.051,.022),(.093,-.030,.008)],.0024)
        jewel("Flower",circlet,pearl,(side*.038,-.096,.038),.0038)
        jewel("Drop",circlet,sapphire,(side*.077,-.065,.039),.0048)
        filigree(circlet,gold,(side*.057,-.088,.004),.022,side*.12)
        star("Morning star",circlet,gold,(side*.077,-.066,.047),.019)
        star("Star fire",circlet,glint,(side*.077,-.071,.047),.011)
        jewel("Pearl",circlet,glint,(side*.023,-.102,.014),.0026,12)
    angle = np.linspace(-2.4,2.4,64)
    crescent = np.column_stack((.019*np.sin(angle),np.full_like(angle,-.104),.083-.019*np.cos(angle),
                                .002+.998*np.cos(angle/2.4*pi*.5)**.85))
    arc("Crescent",circlet,gold,[crescent],.0052,5)
    arc("Crescent fire",circlet,glint,[crescent+(0,-.004,.0,0)],.00068)

def earrings(parent):
    drops = []
    for side in (-1,1):
        clasp = place("Pendant",parent,position=(side*.117,-.058,-.026))
        sweep("Chain",clasp,gold,[(0,0,.006),(0,-.004,-.016),(.001,-.005,-.045)],.00097)
        star("Stars",clasp,gold,(0,-.005,-.016),.012)
        star("Light",clasp,glint,(0,-.007,-.016),.0058)
        jewel("Setting",clasp,gold,(.001,-.005,-.033),.0034,16)
        jewel("Pear",clasp,pearl,(.001,-.006,-.042),(.0055,.0055,.0094),20)
        drops.append(clasp)
    return drops
