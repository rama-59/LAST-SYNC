"""Sixth original map: diagonal deployment, chiral routes, exact C2 gameplay geometry."""
from pathlib import Path
from copy import deepcopy
import math,json
from GenerateResearchMap import Layout,WHITE,TEAL,DARK,SAND,GOLD
ROOT = Path(__file__).resolve().parents[2]
MAPS = ROOT/'Data/Maps'
SQ=math.sqrt(2)
def Uv(_u,_v,_y=0):
    return ((_u-_v)/SQ,_y,(_u+_v)/SQ)

class Terminal(Layout):
    def BoxUv(self,_n,_u,_v,_y,_w,_h,_length,_c=WHITE,_solid=True,_yaw=45):
        self.Box(_n,Uv(_u,_v,_y),(_w,_h,_length),_c,_solid,(0,_yaw,0))
    def ModelUv(self,_n,_kit,_name,_u,_v,_y,_size,_yaw=45,_solid=True):
        self.Model(_n,_kit,_name,Uv(_u,_v,_y),_size,_yaw,_solid)
    def WallUv(self,_n,_u,_v,_width=4,_height=2.8,_y=0,_yaw=45,_depth=.85):
        self.ModelUv(_n,'space-station','wall',_u,_v,_y,(_width,_height,_depth),_yaw)
    def SightBreak(self,_n,_u,_v,_width,_height=4.8,_base=0,_yaw=45):
        # The opaque box is both the visible wall and its exact gameplay OBB.
        self.BoxUv('SightBreak_'+_n,_u,_v,_base+_height/2,_width,_height,.85,WHITE,_yaw=_yaw)
        self.BoxUv('SightBreak_'+_n+'_Band',_u,_v,_base+_height*.68,_width+.012,.3,.862,TEAL,False,_yaw)
        self.BoxUv('SightBreak_'+_n+'_Cap',_u,_v,_base+_height+.025,_width,.05,.85,GOLD,False,_yaw)
    def Ramp(self,_n,_low,_high,_height,_width=4.2):
        a = Uv(*_low)
        b = Uv(*_high)
        dx = b[0]-a[0]
        dz = b[2]-a[2]
        run = math.hypot(dx,dz)
        slope = math.atan2(_height,run)
        yaw = math.degrees(math.atan2(dx,dz))
        length=2*(run/2+.15*math.sin(slope))/math.cos(slope)
        y = _height/2-.15/math.cos(slope)
        p = ((a[0]+b[0])/2,y,(a[2]+b[2])/2)
        self.Box(_n,p,(_width,.3,length),DARK,True,(-math.degrees(slope),yaw,0))
        for side in (-1,1):
            offset = side*(_width/2-.15)
            q = (p[0]+offset*math.cos(math.radians(yaw)),y+.163,p[2]-offset*math.sin(math.radians(yaw)))
            self.Box(_n+f'_Stripe{side}',q,(.1,.015,length-.12),GOLD,False,(-math.degrees(slope),yaw,0))
        for i in range(6):
            t = (i+.5)/6
            h = max(.1,_height*t-.16)
            self.Box(_n+f'_Skirt{i}',(a[0]+t*dx,h/2,a[2]+t*dz),(_width-.06,h,run/6+.02),DARK,True,(0,yaw,0))
    def Pair(self,_callback):
        start = len(self.m_rows)
        _callback()
        originals = deepcopy(self.m_rows[start:])
        self.m_rows[start:] = []
        for o in originals:
            o['n'] = 'A_'+o['n']
            other = deepcopy(o)
            other['n'] = 'B_'+o['n'][2:]
            other['p'] = (-o['p'][0],o['p'][1],-o['p'][2])
            other['r'] = (o['r'][0],(o['r'][1]+180)%360,o['r'][2])
            # 出現地点と誘導線の色だけを変え、反対側の陣地を見分けます。
            if 'SpawnPad' in o['n'] or 'RouteMark' in o['n']:
                other['c'] = (.91,.45,.18)
            self.m_rows.extend((o,other))
    def SaveTerminal(self):
        lines=['HKMAP 5','map_name "CROSSWIND TERMINAL / Diagonal Exchange"','lighting -0.55 1 -0.35 1 0.95 0.84 1 0.73 0.84 0.92 0.33 28 0.14 1']
        def Fmt(_values):
            return ' '.join(f'{value:.8g}' for value in _values)
        for o in self.m_rows:
            lines.append(f'object {json.dumps(o["n"])} {o["t"]} {Fmt(o["p"])} {Fmt(o["r"])} {Fmt(o["s"])} {Fmt(o["c"])} 1 {json.dumps(o["model"])} {int(o["solid"])} {Fmt(o["center"])} {Fmt(o["half"])}')
        (MAPS/'CrosswindTerminal.hkmap').write_text('\n'.join(lines)+'\n',encoding='utf-8')
        print('CrosswindTerminal:',len(self.m_rows),'objects,',sum(o['solid'] for o in self.m_rows),'colliders')

def Build():
    originals={p:p.read_bytes() for p in MAPS.glob('*.hkmap') if p.name!='CrosswindTerminal.hkmap'}
    m=Terminal()
    m.Box('C_SurroundingGround',(0,-.7,0),(125,1,125),(.30,.38,.40),False)
    m.Box('C_Foundation',(0,-.5,0),(74,1,74),SAND)
    # A raised central destination distinct from the flanking bridges. Four offset approaches.
    m.BoxUv('C_ContestStage',0,0,.6,14,1.2,14,WHITE)
    m.BoxUv('C_ContestInlay',0,0,1.213,12.5,.022,12.5,TEAL,False)
    m.Box('C_ControlCore',(0,2.5,0),(2.4,2.6,2.4),DARK)
    m.Box('C_ControlBand',(0,3.45,0),(2.44,.25,2.44),GOLD,False)
    m.Box('C_ControlCap',(0,3.86,0),(2.7,.12,2.7),WHITE,False)
    def Half():
        # Boundary modules are paired around the centre, without imposing mirrored gameplay lanes.
        m.Box('BoundaryNorth',(0,2,36.5),(74,4,1),WHITE)
        m.Box('BoundaryEast',(36.5,2,0),(1,4,72),WHITE)
        m.Box('CopingNorth',(0,4.08,36.5),(74,.16,1.1),DARK,False)
        m.Box('CopingEast',(36.5,4.08,0),(1.1,.16,72),DARK,False)
        # Deployment pocket has two exits around an opaque screen, with three inward-facing starts.
        for i,v in enumerate((-4,0,4)):
            m.Add(f'Spawn_{i}','PlayerSpawn',Uv(-40,v,1.00003),(.5,.5,.5),_solid=False,_r=(0,45,0))
            m.BoxUv(f'SpawnPad_{i}',-40,v,.014,3,.028,3,TEAL,False)
        for i,v in enumerate((-8.25,-2.75,2.75,8.25)):
            m.WallUv(f'SpawnScreen_{i}',-34,v,5.5,4.4,_depth=1)
        for v in (-10.7,10.7):
            m.ModelUv(f'SpawnPillar_{v}','space-station','wall-pillar',-34,v,0,(1.5,4.4,1.25))
        # Offset equipment and walls make the centre approach bend, rather than a straight diagonal shot.
        m.ModelUv('ApproachLab','industrial','building-j',-25,3,0,(6,4.2,5))
        m.WallUv('ApproachBaffle',-23,-5,8,3.2)
        m.ModelUv('ApproachVault','space-station','container-tall',-20,7,0,(2,2.7,2))
        m.ModelUv('InnerPillar','space-station','wall-pillar',-17,-7,0,(1.8,3,1.5),_yaw=135)
        m.Ramp('CentralRampMain',(-13,-3),(-7,-3),1.2)
        m.Ramp('CentralRampSide',(-3,13),(-3,7),1.2)
        m.WallUv('CentralFullCover',-3.5,3.5,3.1,2.7,_y=1.2,_yaw=0,_depth=.9)
        # A split side terrace joined by a narrow bridge: open ground passage remains beneath.
        for u in (-17,-7):
            m.BoxUv(f'UpperDeck_{u}',u,19,2.8,7,.4,6,WHITE)
        m.BoxUv('FlankBridge',-12,19,2.8,3.8,.4,4.2,WHITE)
        for u in (-18,-6):
            m.ModelUv(f'BridgeSupport_{u}','space-station','wall-pillar',u,21,0,(1.5,2.6,1.5))
        m.Ramp('UpperRampHome',(-26,19),(-20,19),3)
        m.Ramp('UpperRampCentre',(-12,5.5),(-12,17.1),3)
        m.ModelUv('UpperEquipmentHut','industrial','building-j',-17,21,3,(2.5,2.8,4))
        m.WallUv('UpperFullCover',-5.4,20,3,2.7,_y=3)
        m.BoxUv('UpperEndRail',-4.1,19,3.5,6.8,1,.22,TEAL)
        # Bridge rails protect its outside edge; the centre-side edge is the second ramp entrance.
        m.BoxUv('BridgeOuterRail',-12,20.85,3.5,.18,1,4.2,TEAL)
        m.BoxUv('UpperOuterRail',-17,22.35,3.5,.18,1,6,TEAL)
        m.BoxUv('UpperInnerRail',-7,15.65,3.5,.18,1,6,TEAL)
        # Ground flank has a dogleg around tall barriers, independent of the raised route.
        m.WallUv('OuterFlankWall',-14,-22,6,3.1,_yaw=135)
        m.WallUv('OuterFlankDogleg',-3,-27,4,3.1)
        m.ModelUv('OuterWarehouse','industrial','building-j',-5,-34,0,(7,5.2,10),_yaw=45)
        m.ModelUv('FlankFreight','industrial','shipping-container-a',-23,-20,0,(2.7,2.7,4.8),_yaw=65)
        m.ModelUv('FlankPillar','space-station','wall-pillar',-8,-19,0,(1.9,3.2,1.7),_yaw=135)
        m.WallUv('TransferWall',-10,-11,4.5,3,_yaw=20)
        m.ModelUv('TransferFreight','industrial','shipping-container-a',-19,-2,0,(2.8,2.6,3.5))
        m.ModelUv('DepotVault','space-station','container-tall',-10,-29,0,(2.6,2.6,2.6))
        # Staggered screens shorten ground/elevated sightlines while all eight ramps stay open.
        m.SightBreak('Contest',-3.6,-1.5,4,3.4,1.2)
        m.SightBreak('InnerLane',-17,-12,8)
        m.SightBreak('OuterLane',9,-26,7)
        m.SightBreak('Arrival',-28,-4,8)
        m.SightBreak('Terrace',-17,16,6,2.8,3,_yaw=135)
        m.SightBreak('RampDivider',-7.5,11,3.5,_yaw=135)
        m.SightBreak('Transfer',-24,-14,5)
        # Thin markings and repeated supports make the diagonal routes clear from the overhead view.
        for u,v,length in ((-39,0,3),(-30,-12.8,5),(-24,-12.8,5),(-16,-3,4)):
            m.BoxUv(f'RouteMark_{u}',u,v,.021,.18,.02,length,TEAL,False)
        for u in (-29,-27,-25):
            m.BoxUv(f'RouteChevron_{u}',u,12.5,.021,2,.02,.3,GOLD,False)
        for u in (-18,-12,-6):
            m.BoxUv(f'OuterLine_{u}',u,-28,.021,.12,.02,4,WHITE,False)
        for z in (-28,-20,-12,-4,4,12,20,28):
            m.Model(f'PerimeterPillar_{z}','space-station','wall-pillar',(35.85,0,z),(1,4,.3),_yaw=90,_solid=False)
        # Background architecture also follows the rotational pairing and stays outside play bounds.
        m.Model('BackgroundTerminal','industrial','building-f',(-43,0,25),(10,10.7,7.2),_yaw=90,_solid=False)
        m.Model('BackgroundSolar','industrial','solar-panel-landscape-group',(-43,0,12),(6,1.6,3),_yaw=90,_solid=False)
    m.Pair(Half)
    m.SaveTerminal()
    # 今回の出力先以外は、生成前と同じバイト列であることを確認します。
    for p, b in originals.items():
        assert p.read_bytes() == b, p
    print('All existing map bytes preserved.')
if __name__ == '__main__':
    Build()
