"""Copy the two original HKMAP5 maps into wider layouts; never write originals."""
from pathlib import Path
from copy import deepcopy
import hashlib
import json
import shlex

ROOT = Path(__file__).resolve().parents[2]
MAPS = ROOT / 'Data/Maps'

def Sign(_value):
    if _value > 0:
        return 1
    if _value < 0:
        return -1
    return 0

class Layout:
    def __init__(self, _source, _title):
        self.m_source = MAPS / _source
        self.m_originalBytes = self.m_source.read_bytes()
        lines = self.m_originalBytes.decode('utf-8-sig').splitlines()
        if lines[0] != 'HKMAP 5':
            raise ValueError('Expected authored HKMAP5 source')
        self.m_header = [lines[0], 'map_name ' + json.dumps(_title), lines[2]]
        self.m_objects = []
        for line in lines[3:]:
            # 空行はオブジェクトのレコードではないため読み飛ばします。
            if not line.strip():
                continue
            row = shlex.split(line)
            if row[0] != 'object' or len(row) != 24:
                raise ValueError(line)
            self.m_objects.append(dict(name=row[1], kind=row[2], p=list(map(float,row[3:6])),
                r=list(map(float,row[6:9])), s=list(map(float,row[9:12])), color=list(map(float,row[12:15])),
                ground=int(row[15]), model=row[16], solid=int(row[17]),
                center=list(map(float,row[18:21])), half=list(map(float,row[21:24]))))
    def Get(self, _name):
        return next(o for o in self.m_objects if o['name']==_name)
    def Copy(self, _template, _name, _p, _size=None):
        obj = deepcopy(self.Get(_template))
        obj['name'] = _name
        obj['p'] = list(_p)
        # サイズ未指定なら、複製元の寸法をそのまま使います。
        if _size is not None:
            obj['s'] = list(_size)
        self.m_objects.append(obj)
        return obj
    def ExpandPerimeter(self):
        self.Get('Foundation')['s']=[62,1,52]
        for o in self.m_objects:
            n = o['name']
            p = o['p']
            s = o['s']
            if n.startswith(('Boundary_Z','Coping_Z')):
                p[2] += Sign(p[2])*5
                s[0] = 62
            elif n.startswith(('Boundary_X','Coping_X')):
                p[0] += Sign(p[0])*6
                s[2] += 10
    def Save(self, _filename):
        if _filename not in ('CopperYardWide.hkmap','SolsticeCourtWide.hkmap'):
            raise ValueError('Only the two new derivative outputs may be written')
        def Num(_values):
            return ' '.join(f'{v:.6g}' for v in _values)
        lines=list(self.m_header)
        for o in self.m_objects:
            lines.append(f'object {json.dumps(o["name"])} {o["kind"]} {Num(o["p"])} {Num(o["r"])} {Num(o["s"])} {Num(o["color"])} {o["ground"]} {json.dumps(o["model"])} {o["solid"]} {Num(o["center"])} {Num(o["half"])}')
        (MAPS/_filename).write_text('\n'.join(lines)+'\n',encoding='utf-8')
        # 派生マップの保存先を誤って元マップにしていないか確認します。
        if self.m_source.read_bytes() != self.m_originalBytes:
            raise RuntimeError('Source unexpectedly changed')
        print(_filename,len(self.m_objects),'objects',sum(o['solid'] for o in self.m_objects),'colliders',
            'source SHA256',hashlib.sha256(self.m_originalBytes).hexdigest())

def Copper():
    m=Layout('CopperYard.hkmap','COPPER YARD WIDE / Foundry 07 Expansion')
    m.ExpandPerimeter()
    for o in m.m_objects:
        n = o['name']
        p = o['p']
        s = o['s']
        if n.startswith(('Spawn_','SpawnCover_','SpawnCap_','SpawnPad_')):
            p[0] += Sign(p[0])*6
            p[2] += Sign(p[2])*4
        elif n.startswith('Container_'):
            p[0] += Sign(p[0])*3
            p[2] += Sign(p[2])*3
        elif n.startswith(('Loading','Deck')):
            p[2]+=3 # Move the whole ramp/deck assembly together, preserving its proven joint.
        elif n.startswith(('WallRib_','WallPanel_','GatePanel')) or (n.startswith('Sign_') and abs(p[2])>19):
            p[2]+=Sign(p[2])*5
        elif n.startswith('ServiceLine_'):
            p[2] += Sign(p[2])*4
            s[0] += 12
        elif n.startswith('CrossLine_'):
            p[0] += Sign(p[0])*3
            s[2] += 8
        elif n.startswith(('Gantry','Hoist','FactoryBackdrop','Smokestack','WaterTower','TankBank')):
            if abs(p[0]) > 24:
                p[0] += Sign(p[0])*6
            if abs(p[2]) > 20:
                p[2] += Sign(p[2])*5
            if n.startswith('FactoryBackdrop'):
                # Imported building pivots are asymmetric; keep the entire scenery outside walls.
                for axis,edge in ((0,31.5),(2,26.5)):
                    if abs(p[axis])>edge-2:
                        side=Sign(p[axis])
                        inner=p[axis]+(o['center'][axis]-side*o['half'][axis])*s[axis]
                        # 外側へ移した後も、建物が壁の内側へ突き出す場合は押し戻します。
                        if side*inner < edge:
                            p[axis] += side*edge-inner
    # Continue the architectural wall rhythm through the new end bays.
    for x in (-28,-24,24,28):
        for z in (-25,25):
            m.Copy('WallRib_-22_-20',f'ExtensionRib_{x}_{z}',(x,2,z))
            m.Copy('WallPanel_-22_-20',f'ExtensionPanel_{x}_{z}',(x,2.4,z))
    for x in (-27,-24,24,27):
        m.Copy('CenterDash_0',f'ExtensionDash_{x}',(x,.02,0))
    # Four small containers make intermediate cover along the new north/south bypasses.
    for x in (-8,8):
        for z in (-21,21):
            obj=m.Copy('Container_2',f'BypassContainer_{x}_{z}',(x,0,z))
            obj['s'][0] *= 1.4/3.2
            obj['s'][2] *= 3.0/5.6
    m.Save('CopperYardWide.hkmap')

def Court():
    m=Layout('SolsticeCourt.hkmap','SOLSTICE COURT WIDE / Garden Campus Expansion')
    m.ExpandPerimeter()
    for o in m.m_objects:
        n = o['name']
        p = o['p']
        s = o['s']
        if n.startswith(('Spawn_','ArrivalPad_','Planter_','PlanterLip_','PlanterSoil_','TreeTrunk_','CampusTree_','PlanterFlowers_')):
            p[0]+=Sign(p[0])*6
            # Flowers have local +/-1 offsets; shift their complete planter group.
            if abs(p[2]) > 10:
                p[2] += Sign(p[2])*4
        elif n.startswith(('Pavilion','RoofEdge','Bench','SolarArray')):
            p[0] += Sign(p[0])*3
            p[2] += Sign(p[2])*3
        elif n.startswith(('Portal','FacadeWindow','WindowSill','Sign_')):
            p[2]+=Sign(p[2])*5
        elif n.startswith('PavingJointX_'):
            s[2] += 10
        elif n.startswith('PavingJointZ_'):
            s[0] += 12
        elif n.startswith('CampusPathZ_'):
            p[2] += Sign(p[2])*4
            s[0] += 12
        elif n.startswith('CampusPathX_'):
            p[0] += Sign(p[0])*6
            s[2] += 8
        elif n.startswith('GardenBackdrop_'):
            p[2] += Sign(p[2])*5
        elif n.startswith('SideGarden_'):
            p[0] += Sign(p[0])*6
        elif n.startswith('LowGardenWall_'):
            p[2] += Sign(p[2])*2
    for x in (-27,-24,24,27):
        m.Copy('PavingJointX_0',f'ExtensionJointX_{x}',(x,.008,0))
    for z in (-24,-21,21,24):
        m.Copy('PavingJointZ_0',f'ExtensionJointZ_{z}',(0,.009,z))
    for z in (-24.95,24.95):
        for x in (-26,26):
            m.Copy('FacadeWindow_-20_-19.95',f'ExtensionWindow_{x}_{z}',(x,2.25,z))
            m.Copy('WindowSill_-20_-19.95',f'ExtensionSill_{x}_{z}',(x,1.48,z))
    for side in (-1,1):
        for z in (-18,0,18):
            m.Copy('PavilionScreen_0',f'ArrivalScreen_{side}_{z}',(side*22.2,1.05,z),(.25,2.1,3.2))
            m.Copy('PavilionPanel_0',f'ArrivalScreenBand_{side}_{z}',(side*22.04,1.75,z),(.04,.25,2.6))
    # Two offset low garden islands divide the longer end routes without sealing them.
    for x,z in ((-5,-20),(5,20)):
        m.Copy('GardenBase',f'ExtensionGarden_{z}',(x,.3,z),(5,.6,2.4))
        m.Copy('GardenSoil',f'ExtensionSoil_{z}',(x,.615,z),(4.7,.025,2.1))
        for dx in (-1.5,1.5):
            m.Copy('GardenBush_-2.5_-2.3',f'ExtensionBush_{z}_{dx}',(x+dx,.63,z))
        for dx in (-.6,0,.6):
            m.Copy('SculptureFlowers_-2.5_-1',f'ExtensionFlowers_{z}_{dx}',(x+dx,.64,z))
    m.Save('SolsticeCourtWide.hkmap')

if __name__=='__main__':
    Copper()
    Court()
