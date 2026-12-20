"""Original architectural layouts dressed with official Kenney CC0 models. Deterministic output."""
from pathlib import Path
import math
import sys

# 出力先の指定がなければ、このリポジトリのデータを使います。
if len(sys.argv) > 1:
    root = Path(sys.argv[1])
else:
    root = Path(__file__).resolve().parents[2]
dest = root / 'Data/Maps'
dest.mkdir(parents=True, exist_ok=True)

class Map:
    def __init__(self, _name, _light):
        self.m_name = _name
        self.m_light = _light
        self.m_objects = []
    def Add(self, _name, _kind, _p, _s, _c, _solid=False, _r=(0,0,0), _ground=True, _center=(0,0,0), _half=(.5,.5,.5)):
        self.m_objects.append((_name,_kind,_p,_r,_s,_c,int(_ground),'',int(_solid),_center,_half))
    def Box(self,_n,_p,_s,_c,_solid=False,_r=(0,0,0)):
        self.Add(_n,'Box',_p,_s,_c,_solid,_r)
    def Cyl(self,_n,_p,_s,_c):
        self.Add(_n,'Cylinder',_p,_s,_c)
    def Model(self,_n,_kit,_asset,_p,_size,_solid=False,_yaw=0,_tint=(1,1,1)):
        path=f'Data/Models/Portfolio/{_kit}/{_asset}.obj'
        vertices=[tuple(map(float,line.split()[1:4])) for line in (root/path).read_text().splitlines() if line.startswith('v ')]
        lo=[min(v[i] for v in vertices) for i in range(3)]
        hi=[max(v[i] for v in vertices) for i in range(3)]
        scale=tuple(_size[i]/(hi[i]-lo[i]) for i in range(3))
        # Assimp's left-handed import reflects OBJ Z; bounds must reflect it too.
        center=((lo[0]+hi[0])/2,(lo[1]+hi[1])/2,-(lo[2]+hi[2])/2)
        half=tuple((hi[i]-lo[i])/2 for i in range(3))
        self.m_objects.append((_n,'Model',_p,(0,_yaw,0),scale,_tint,1,path,int(_solid),center,half))
    def Spawn(self,_x,_z,_yaw,_n):
        self.Add('Spawn_'+_n,'PlayerSpawn',(_x,1.00003,_z),(.5,.5,.5),(1,0,1),False,(0,_yaw,0))
    def Save(self, _file):
        lines=['HKMAP 5',f'map_name "{self.m_name}"','lighting '+' '.join(map(str,self.m_light))]
        for n,t,p,r,s,c,g,model,collision,center,half in self.m_objects:
            def Nums(_values):
                return ' '.join(f'{value:.6g}' for value in _values)
            lines.append(f'object "{n}" {t} {Nums(p)} {Nums(r)} {Nums(s)} {Nums(c)} {g} "{model}" {collision} {Nums(center)} {Nums(half)}')
        (dest/_file).write_text('\n'.join(lines)+'\n',encoding='utf-8')
        print(_file, len(self.m_objects), 'objects',sum(o[8] for o in self.m_objects),'colliders')

def Perimeter(_m, _wall, _trim, _floor):
    _m.Box('SurroundingGround',(0,-.55,0),(100,1,100),tuple(v*.72 for v in _floor))
    _m.Box('Foundation',(0,-.5,0),(50,1,42),_floor,True)
    for z in (-20.5,20.5):
        _m.Box(f'Boundary_Z{z}',(0,2,z),(50,4,1),_wall,True)
        _m.Box(f'Coping_Z{z}',(0,4.12,z),(50,.24,1.2),_trim)
    for x in (-24.5,24.5):
        _m.Box(f'Boundary_X{x}',(x,2,0),(1,4,40),_wall,True)
        _m.Box(f'Coping_X{x}',(x,4.12,0),(1.2,.24,41),_trim)

def Digit(_m,_x,_y,_z,_value,_col,_scale=1):
    segments={0:'abcedf',1:'bc',2:'abged',3:'abgcd',4:'fgbc',5:'afgcd',6:'afgecd',7:'abc',8:'abcdefg',9:'abfgcd'}
    pos={'a':(0,.7,0,.7,.12),'g':(0,0,0,.7,.12),'d':(0,-.7,0,.7,.12),
         'f':(-.35,.35,0,.12,.7),'b':(.35,.35,0,.12,.7),'e':(-.35,-.35,0,.12,.7),'c':(.35,-.35,0,.12,.7)}
    for seg in segments[_value]:
        dx,dy,_,w,h = pos[seg]
        _m.Box(f'Sign_{_x}_{_z}_{seg}',(_x+dx*_scale,_y+dy*_scale,_z),(w*_scale,h*_scale,.04),_col)

steel=(.13,.23,.26)
dark=(.08,.12,.14)
teal=(.18,.46,.48)
orange=(.97,.39,.09)
cream=(.84,.82,.69)
m=Map('COPPER YARD / Foundry 07',(-.65,1,-.45,1,.78,.59,1,.53,.68,.77,.3,32,.18,1))
Perimeter(m,steel,orange,(.25,.29,.30))
# Repeated structural bays establish a coherent industrial enclosure.
for x in range(-22,23,4):
    for z in (-20,20):
        m.Box(f'WallRib_{x}_{z}',(x,2,z),(.23,4,.3),dark)
        m.Box(f'WallPanel_{x}_{z}',(x,2.4,z),(3.3,1.55,.08),teal)
for z in (-17,17):
    m.Box(f'ServiceLine_{z}',(0,.012,z),(45,.018,.16),orange)
for x in (-13,13):
    m.Box(f'CrossLine_{x}',(x,.014,0),(.14,.02,34),cream)
for x in range(-21,22,3):
    m.Box(f'CenterDash_{x}',(x,.02,0),(1.3,.025,.12),cream)
# Central condenser island: collision comes from the pedestal and square equipment housing.
m.Box('MachinePlinth',(0,.2,0),(7,.4,7),dark,True)
m.Box('CondenserHousing',(0,1.85,0),(5.8,2.9,4.6),steel,True)
m.Cyl('CopperVessel',(0,4,0),(3.4,3.2,3.4),teal)
for y in (2.5,3,4.8,5.5):
    m.Cyl(f'VesselBand_{y}',(0,y,0),(3.55,.12,3.55),orange)
m.Cyl('ExhaustStem',(0,6,0),(.8,1,.8),dark)
m.Cyl('ExhaustCap',(0,6.55,0),(1.1,.14,1.1),cream)
for x in (-2.98,2.98):
    for z in (-1.5,-.5,.5,1.5):
        m.Box(f'CoolingFin_{x}_{z}',(x,1.85,z),(.12,2.2,.11),orange)
for z in (-2.34,2.34):
    m.Box(f'MachinePanel_{z}',(0,1.8,z),(2.3,1.35,.08),dark)
    if z < 0:
        signOffset = -.06
    else:
        signOffset = .06
    Digit(m,0,1.8,z + signOffset,7,orange,.65)
# Offset container cover leaves two wide outer routes and short cross connections.
for i,(x,z) in enumerate(((-9,-10),(9,10),(-9,10),(9,-10))):
    if i < 2:
        height = 2.8
    else:
        height = 1.2
    if i%2 == 0:
        col = teal
    else:
        col = orange
    m.Model(f'Container_{i}','industrial','shipping-container-a',(x,0,z),(3.2,height,5.6),True,90)
# Spawn pockets: cover at the center-facing side, open exits north and south.
for side in (-1,1):
    for j,z in enumerate((-14,0,14)):
        x = side*20
        # 左右の陣地から中央へ向くように出現方向を変えます。
        if side < 0:
            spawnYaw = 90
        else:
            spawnYaw = -90
        m.Spawn(x,z,spawnYaw,f'{side}_{j}')
        m.Box(f'SpawnCover_{side}_{j}',(side*16.5,.9,z),(1.2,1.8,3.4),steel,True)
        m.Box(f'SpawnCap_{side}_{j}',(side*16.5,1.84,z),(1.32,.1,3.5),orange)
        m.Box(f'SpawnPad_{side}_{j}',(x,.009,z),(3,.012,2.5),teal)
# Traversable loading platform and shallow ramp; an alternate elevated firing position.
m.Box('LoadingDeck',(0,1.75,14),(8,.5,5),steel,True)
m.Box('LoadingRamp',(0,.995,8.5),(3,.3,7.38),steel,True,(-18.435,0,0))
for x in (-3.8,3.8):
    m.Box(f'DeckCover_{x}',(x,2.6,14),(.35,1.2,5),orange,True)
m.Box('DeckBackCover',(0,2.6,16.3),(7.4,1.2,.3),steel,True)
for x in (-3,3):
    m.Box(f'DeckSupport_{x}',(x,.9,14),(.4,1.8,4),dark,True)
# Distant gantry is outside the movement boundary; no invisible gameplay obstacles.
for x in (-18,18):
    m.Box(f'GantryLeg_{x}',(x,5.5,22),(1,11,1),orange)
m.Box('GantryBeam',(0,10.5,22),(38,1.1,1.1),orange)
for x in range(-16,17,4):
    if x%8:
        braceAngle = 25
    else:
        braceAngle = -25
    m.Box(f'GantryBrace_{x}',(x,9.9,22),(3.4,.16,.2),dark,False,(0,0,braceAngle))
m.Box('Hoist',(6,9.5,22),(2,1,1.8),dark)
m.Box('HoistCable',(6,6.5,22),(.06,5,.06),cream)
m.Box('GatePanel',(0,2,-19.92),(7,3.8,.1),dark)
Digit(m,-.65,2.2,-19.82,0,orange,1.35)
Digit(m,.65,2.2,-19.82,7,orange,1.35)
# Factory skyline remains beyond the solid perimeter, keeping travel lanes clear.
for i,(x,z,asset,size) in enumerate(((-16,29,'building-a',(17,11,10)),(7,30,'building-c',(16,10,13)),(29,8,'building-f',(11,15,16)),(-31,-8,'building-a',(12,8,15)))):
    m.Model(f'FactoryBackdrop_{i}','industrial',asset,(x,0,z),size)
for x in (-18,-11):
    m.Model(f'Smokestack_{x}','industrial','chimney-large',(x,9,29),(2.4,9,2.4))
m.Model('WaterTower','industrial','water-tower',(19,0,28),(5,17,5))
for x in (-1.7,1.7):
    m.Model(f'CoolingTank_{x}','industrial','detail-tank',(x,3.3,0),(1.3,1.1,1.5))
m.Model('TankBank','industrial','detail-tank-large',(0,0,-25),(7,5,7))
m.Save('CopperYard.hkmap')

white=(.91,.89,.80)
sand=(.72,.58,.40)
aqua=(.15,.55,.58)
leaf=(.25,.43,.21)
soil=(.28,.24,.17)
m=Map('SOLSTICE COURT / Garden Research Campus',( .65,1,-.55,1,.96,.82,1,.76,.85,1,.34,24,.12,1))
Perimeter(m,white,sand,(.72,.69,.58))
# Courtyard paving and a continuous turquoise wayfinding band.
for x in range(-21,22,3):
    m.Box(f'PavingJointX_{x}',(x,.008,0),(.025,.01,39),sand)
for z in range(-18,19,3):
    m.Box(f'PavingJointZ_{z}',(0,.009,z),(47,.012,.025),sand)
for z in (-16,16):
    m.Box(f'CampusPathZ_{z}',(0,.015,z),(45,.022,.22),aqua)
for x in (-20,20):
    m.Box(f'CampusPathX_{x}',(x,.016,0),(.22,.022,32),aqua)
# Central sculpture garden interrupts the long center sightline without closing the ring.
m.Box('GardenBase',(0,.3,0),(8,.6,7),sand,True)
m.Box('GardenSoil',(0,.615,0),(7.3,.025,6.3),soil)
m.Box('SculptureFoot',(0,.85,0),(2.5,.5,2.5),white,True)
m.Box('SculptureFinA',(-.65,2.7,0),(.45,3.2,1.1),aqua,True,(0,0,-15))
m.Box('SculptureFinB',(.75,2.4,0),(.5,2.6,1.1),sand,True,(0,0,25))
for x in (-2.5,2.5):
    for z in (-2.3,2.3):
        m.Model(f'GardenBush_{x}_{z}','nature','plant_bushDetailed',(x,.63,z),(1.8,.85,1.8),_tint=(.8,.85,.66))
# Four pavilion corners with real solid walls, broad entrances and open sightlines beneath roofs.
for i,(x,z) in enumerate(((-11,-10),(11,10),(-11,10),(11,-10))):
    for dx in (-3.3,3.3):
        for dz in (-2.3,2.3):
            m.Box(f'PavilionColumn_{i}_{dx}_{dz}',(x+dx,1.7,z+dz),(.35,3.4,.35),sand,True)
    m.Box(f'PavilionRoof_{i}',(x,3.65,z),(7.6,.35,5.8),white,True)
    m.Box(f'RoofEdge_{i}',(x,3.46,z),(7.8,.12,6),aqua)
    # One solid back screen per pavilion creates usable protection and three exits.
    if z > 0:
        backOffset = 2.35
    else:
        backOffset = -2.35
    back = z + backOffset
    m.Box(f'PavilionScreen_{i}',(x,1.3,back),(5.8,2.6,.28),white,True)
    if z > 0:
        panelOffset = -.18
    else:
        panelOffset = .18
    m.Box(f'PavilionPanel_{i}',(x,1.7,back+panelOffset),(3.7,.8,.04),aqua)
    for dx in (-2.5,2.5):
        m.Box(f'Bench_{i}_{dx}',(x+dx,.48,z),(.6,.18,2.4),sand,True)
        for dz in (-.85,.85):
            m.Box(f'BenchFoot_{i}_{dx}_{dz}',(x+dx,.2,z+dz),(.4,.4,.18),white,True)
# Planter islands create staggered cover along both flanks.
for side in (-1,1):
    for j,z in enumerate((-14,0,14)):
        if side < 0:
            spawnYaw = 90
        else:
            spawnYaw = -90
        m.Spawn(side*21,z,spawnYaw,f'{side}_{j}')
        m.Box(f'ArrivalPad_{side}_{j}',(side*21,.025,z),(2.5,.035,2.4),white)
        m.Box(f'Planter_{side}_{j}',(side*17.4,.65,z),(2,1.3,3),white,True)
        m.Box(f'PlanterLip_{side}_{j}',(side*17.4,1.32,z),(2.13,.12,3.12),sand)
        m.Box(f'PlanterSoil_{side}_{j}',(side*17.4,1.39,z),(1.8,.03,2.8),soil)
        m.Box(f'TreeTrunk_{side}_{j}',(side*17.4,2.05,z),(.28,1.4,.28),sand,True)
        m.Model(f'CampusTree_{side}_{j}','nature','tree_oak',(side*17.4,1.4,z),(2.5,3.5,2.7),_tint=(.8,.84,.62))
        for dz in (-1,1):
            m.Model(f'PlanterFlowers_{side}_{j}_{dz}','nature','flower_yellowA',(side*17.4,1.41,z+dz),(.45,.5,.45))
# North/south portals and facade rhythm make orientation immediately recognizable.
for z in (-19.95,19.95):
    m.Box(f'Portal_{z}',(0,1.7,z),(6.5,3.4,.12),aqua)
    for x in (-3.6,3.6):
        m.Box(f'PortalJamb_{x}_{z}',(x,1.75,z),(.4,3.5,.5),sand)
    m.Box(f'PortalHeader_{z}',(0,3.7,z),(8,.4,.6),sand)
    for x in (-20,-15,-10,10,15,20):
        m.Box(f'FacadeWindow_{x}_{z}',(x,2.25,z),(2.2,1.4,.06),aqua)
        m.Box(f'WindowSill_{x}_{z}',(x,1.48,z),(2.5,.12,.3),sand)
Digit(m,0,2.2,-19.81,2,white,1.15)
for z in (-8,8):
    for x in (-3.3,3.3):
        m.Box(f'LowGardenWall_{x}_{z}',(x,.6,z),(2.2,1.2,.5),white,True)
# Sun panels identify the campus's research use; distant tree rows finish the skyline.
for x,z in ((-11,-10),(11,10),(-11,10),(11,-10)):
    m.Model(f'SolarArray_{x}_{z}','industrial','solar-panel-landscape-group',(x,3.84,z),(5,.8,3.2))
for x in range(-25,26,5):
    for z in (-25,25):
        m.Model(f'GardenBackdrop_{x}_{z}','nature','tree_oak',(x,0,z),(4,7,4.5),_tint=(.8,.84,.62))
for side in (-1,1):
    for z in range(-15,16,6):
        m.Model(f'SideGarden_{side}_{z}','nature','tree_small',(side*29,0,z),(3,6,3),_tint=(.8,.84,.62))
for x in (-2.5,2.5):
    for z in (-1,0,1):
        m.Model(f'SculptureFlowers_{x}_{z}','nature','flower_yellowA',(x,.64,z),(.65,.65,.65))
m.Save('SolsticeCourt.hkmap')
