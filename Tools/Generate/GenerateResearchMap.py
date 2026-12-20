"""Author Meridian Research as a fifth standalone map; preserve all four previous maps."""
from pathlib import Path
import math,json,hashlib
ROOT=Path(__file__).resolve().parents[2]
MAPS=ROOT/'Data/Maps'
OLD=('CopperYard','SolsticeCourt','CopperYardWide','SolsticeCourtWide')
WHITE=(.83,.86,.83)
TEAL=(.14,.43,.46)
DARK=(.20,.28,.31)
SAND=(.65,.59,.46)
GOLD=(.90,.57,.18)

class Layout:
    def __init__(self):
        self.m_rows = []
    def Add(self,_n,_t,_p,_s,_c=WHITE,_solid=False,_r=(0,0,0),_model='',_center=(0,0,0),_half=(.5,.5,.5)):
        self.m_rows.append(dict(n=_n,t=_t,p=_p,s=_s,c=_c,solid=_solid,r=_r,model=_model,center=_center,half=_half))
    def Box(self,_n,_p,_s,_c=WHITE,_solid=True,_r=(0,0,0)):
        self.Add(_n,'Box',_p,_s,_c,_solid,_r)
    def Model(self,_n,_kit,_name,_p,_size,_yaw=0,_solid=True):
        path=f'Data/Models/Portfolio/{_kit}/{_name}.obj'
        vs=[tuple(map(float,l.split()[1:4])) for l in (ROOT/path).read_text().splitlines() if l.startswith('v ')]
        lo = [min(v[i] for v in vs) for i in range(3)]
        hi = [max(v[i] for v in vs) for i in range(3)]
        scale=tuple(_size[i]/(hi[i]-lo[i]) for i in range(3))
        center=((lo[0]+hi[0])/2,(lo[1]+hi[1])/2,-(lo[2]+hi[2])/2)
        half = tuple((hi[i]-lo[i])/2 for i in range(3))
        a = math.radians(_yaw)
        dx = center[0]*scale[0]
        dz = center[2]*scale[2]
        # p is the desired footprint center and bottom, including asymmetric OBJ pivots.
        position=(_p[0]-dx*math.cos(a)-dz*math.sin(a),_p[1]-lo[1]*scale[1],_p[2]+dx*math.sin(a)-dz*math.cos(a))
        self.Add(_n,'Model',position,scale,(1,1,1),_solid,(0,_yaw,0),path,center,half)
    def Wall(self,_n,_x,_z,_width=4,_height=3.2,_y=0,_yaw=0,_depth=.85):
        self.Model(_n,'space-station','wall',(_x,_y,_z),(_width,_height,_depth),_yaw)
    def Pillar(self,_n,_x,_z,_y=0,_height=3.2):
        self.Model(_n,'space-station','wall-pillar',(_x,_y,_z),(1.8,_height,1.5),90)
    def Save(self):
        lines=['HKMAP 5','map_name "MERIDIAN RESEARCH / Twin Terrace Laboratory"','lighting -0.6 1 -0.45 1 0.94 0.80 1 0.72 0.83 0.90 0.32 28 0.14 1']
        def Fmt(_values):
            return ' '.join(f'{value:.7g}' for value in _values)
        for o in self.m_rows:
            lines.append(f'object {json.dumps(o["n"])} {o["t"]} {Fmt(o["p"])} {Fmt(o["r"])} {Fmt(o["s"])} {Fmt(o["c"])} 1 {json.dumps(o["model"])} {int(o["solid"])} {Fmt(o["center"])} {Fmt(o["half"])}')
        (MAPS/'MeridianResearch.hkmap').write_text('\n'.join(lines)+'\n',encoding='utf-8')
        print('MeridianResearch:',len(self.m_rows),'objects,',sum(o['solid'] for o in self.m_rows),'colliders')

def Build():
    before={n:(MAPS/(n+'.hkmap')).read_bytes() for n in OLD}
    m=Layout()
    m.Box('SurroundingGround',(0,-.7,0),(130,1,115),(.35,.41,.42),False)
    m.Box('Foundation',(0,-.5,0),(74,1,62),SAND)
    for z in (-30.5,30.5):
        m.Box(f'BoundaryZ_{z}',(0,2.2,z),(74,4.4,1),WHITE)
        # 壁の内側へ帯をずらすため、南北でずらす方向を変えます。
        if z > 0:
            stripeDirection = 1
        else:
            stripeDirection = -1
        m.Box(f'PerimeterStripeZ_{z}',(0,3.55,z-.51*stripeDirection),(73,.35,.04),TEAL,False)
        m.Box(f'PerimeterCopingZ_{z}',(0,4.47,z),(74,.14,1.15),DARK,False)
    for x in (-36.5,36.5):
        m.Box(f'BoundaryX_{x}',(x,2.2,0),(1,4.4,60),WHITE)
        m.Box(f'PerimeterCopingX_{x}',(x,4.47,0),(1.15,.14,60),DARK,False)
    # Six separate arrival alcoves: tall front shields and side partitions block spawn-to-spawn sight.
    for side in (-1,1):
        for z in (-23,0,23):
            if side < 0:
                spawnYaw = 90
            else:
                spawnYaw = -90
            m.Add(f'Spawn_{side}_{z}','PlayerSpawn',(side*32,1.00003,z),(.5,.5,.5),_solid=False,_r=(0,spawnYaw,0))
            m.Box(f'ArrivalPad_{side}_{z}',(side*32,.015,z),(4.5,.03,4),TEAL,False)
            # 北・南・中央の出現地点ごとに、前面の遮蔽を配置します。
            if z < 0:
                centers = (-26, -22, -18)
            elif z > 0:
                centers = (18, 22, 26)
            else:
                centers = (-2, 2)
            for segment in centers:
                m.Wall(f'SpawnShield_{side}_{z}_{segment}',side*28,segment,4,4.4,_yaw=90,_depth=1)
            m.Pillar(f'ArrivalPillar_{side}_{z}',side*28,z-3.5,_height=4.4)
        for z in (-11.5,11.5):
            m.Wall(f'ArrivalDivider_{side}_{z}',side*32,z,7,3.8,_depth=.8)
    # Twin open-underneath terraces; the central bridge forms a second-level circuit.
    for side in (-1,1):
        x=side*16
        m.Box(f'Terrace_{side}',(x,2.975,0),(14,.45,18),WHITE)
        # Supports stay away from all ramp axes and lower transverse corridors.
        for sx in (-5.6,5.6):
            for z in (-6,6):
                m.Pillar(f'TerraceSupport_{side}_{sx}_{z}',x+sx,z,_height=2.74)
        # A room-sized equipment building sits toward the outside edge, leaving the bridge route open.
        if side < 0:
            houseYaw = 90
        else:
            houseYaw = -90
        m.Model(f'UpperServiceHouse_{side}','industrial','building-j',(side*19,3.2,0),(5.2,4.35,6.55),_yaw=houseYaw)
        for z in (-6.7,6.7):
            m.Wall(f'UpperCrossCover_{side}_{z}',side*11,z,3.7,2.7,_y=3.2,_depth=.85)
        # Partial outer parapets; full-height panels interrupt long high-ground firing angles.
        for z in (-6,6):
            m.Wall(f'UpperOuterShield_{side}_{z}',side*22.6,z,4,2.7,_y=3.2,_yaw=90)
        # Four independently usable 4.5m ramps. Top plane and terrace meet continuously at y=3.2.
        slope = math.atan2(3.2,12)
        angle = math.degrees(slope)
        length=2*(6+.15*math.sin(slope))/math.cos(slope)
        rampY=1.6-.15/math.cos(slope)
        for end in (-1,1):
            rz=end*15
            m.Box(f'Ramp_{side}_{end}',(x,rampY,rz),(4.5,.30,length),DARK,True,(end*angle,0,0))
            # Narrow sloped edge stripes help read the route and do not affect collision.
            for edge in (-2.08,2.08):
                m.Box(f'RampStripe_{side}_{end}_{edge}',(x+edge,rampY+.163,rz),(.11,.016,length-.2),GOLD,False,(end*angle,0,0))
            # Solid skirts close the low-clearance wedge beneath each ramp; lower traffic goes around.
            for step in range(6):
                z=end*(20-step*2)
                height=(step+.5)*3.2/6
                m.Box(f'RampSkirt_{side}_{end}_{step}',(x,height/2-.08,z),(4.45,max(.1,height-.16),2.02),DARK)
    m.Box('Skybridge',(0,2.975,0),(18.2,.45,5),WHITE)
    for z in (-2.38,2.38):
        for x in (-6,6):
            m.Box(f'BridgeParapet_{x}_{z}',(x,3.75,z),(5,1.1,.24),TEAL)
    # Two offset full-height bridge screens leave a 2.6m zig-zag passage instead of an open sniper line.
    m.Wall('BridgeScreen_W',-3,-1.0,2.9,2.6,_y=3.2,_yaw=90,_depth=.45)
    m.Wall('BridgeScreen_E',3,1.0,2.9,2.6,_y=3.2,_yaw=90,_depth=.45)
    m.Wall('LowerBridgeDivider',0,0,3,2.45,_yaw=90,_depth=.8)
    # Lower central process yard: two real large tanks with rounded compound physical cores.
    for z in (-15,15):
        m.Box(f'TankPlinth_{z}',(0,.18,z),(6.8,.36,6.8),DARK)
        # OBJ body is centred at local (0,0,0), with small off-axis piping on -Z.
        # Use native uniform scale 4, preserving its industrial proportions.
        path='Data/Models/Portfolio/industrial/detail-tank-large.obj'
        m.Add(f'ProcessTank_{z}','Model',(0,.36,z),(4,4,4),(1,1,1),False,_model=path)
        # Rotated boxes approximate the opaque tank body; a small reinforced lid closes its top.
        # Avoid a large square collider protruding beyond the circular silhouette.
        radius=2.77
        for index in range(8):
            m.Box(f'TankCore_{z}_{index}',(0,1.92,z),(2*radius*math.cos(math.pi/8),3.10,2*radius*math.sin(math.pi/8)),(.67,.72,.73),True,(0,index*22.5,0))
            m.Box(f'TankLidCore_{z}_{index}',(0,3.545,z),(4.3*math.cos(math.pi/8),.23,4.3*math.sin(math.pi/8)),(.67,.72,.73),True,(0,index*22.5,0))
        if z > 0:
            shieldOffset = 5
        else:
            shieldOffset = -5
        m.Wall(f'TankEndShield_{z}',0,z+shieldOffset,5.5,2.8,_depth=.8)
    # Midfield opaque wall islands leave several 3m+ weaving routes under/around the terraces.
    for side in (-1,1):
        for z in (-14,14):
            m.Wall(f'LowerWall_{side}_{z}',side*7,z,4,2.8,_yaw=90)
            m.Pillar(f'LowerPillar_{side}_{z}',side*7,z+3.2,_height=3.4)
        for z in (-25,25):
            if z < 0:
                labYaw = 0
            else:
                labYaw = 180
            m.Model(f'GroundLab_{side}_{z}','industrial','building-j',(side*9,0,z),(4.3,3.6,5.4),_yaw=labYaw)
        # Compact upper-level sample containers add cover without blocking the ramp/bridge spine.
        for z in (-5.8,5.8):
            m.Model(f'UpperSampleVault_{side}_{z}','space-station','container-tall',(side*15,3.2,z),(1.7,2.6,1.7))
    # Floor coding, repeated columns and distant industrial silhouettes unify both kits.
    for x in (-25,25):
        m.Box(f'OuterRouteLine_{x}',(x,.02,0),(.12,.02,53),(.83,.81,.65),False)
    for z in (-27.8,27.8):
        m.Box(f'EndRouteLine_{z}',(0,.022,z),(61,.02,.14),TEAL,False)
    for x in range(-32,33,8):
        for z in (-29.85,29.85):
            m.Model(f'FacadePillar_{x}_{z}','space-station','wall-pillar',(x,0,z),(1,4.4,.35),_solid=False)
    for x in (-30,30):
        m.Model(f'BackgroundLab_{x}','industrial','building-f',(x,0,38),(10,10.7,7.2),_solid=False)
        m.Model(f'BackgroundSolar_{x}','industrial','solar-panel-landscape-group',(x*.65,0,38),(6,1.6,3),_solid=False)
    # A small amount of established greenery softens the arrival zones without serving as fake cover.
    for x in (-33,33):
        for z in (-7,7):
            m.Box(f'Planter_{x}_{z}',(x,.45,z),(2.2,.9,2.2),WHITE)
            m.Model(f'PlanterTree_{x}_{z}','nature','tree_small',(x,.9,z),(2.7,3.5,2.7),_solid=False)
    m.Save()
    # 新規マップの生成で既存マップが変わっていないことを確かめます。
    for n, b in before.items():
        assert (MAPS/(n+'.hkmap')).read_bytes() == b, n
    print('All four prior map bytes preserved.')
if __name__ == '__main__':
    Build()
