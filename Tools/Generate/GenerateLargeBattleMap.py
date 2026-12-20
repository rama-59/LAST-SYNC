"""Deterministic, asset-free 100-spawn district map; never rewrites older maps."""
from pathlib import Path
import argparse
import json

ROOT = Path(__file__).resolve().parents[2]
DESTINATION = ROOT / 'Data/Maps/CopperBasin100.hkmap'
COLORS = ((.16,.43,.46), (.72,.32,.12), (.35,.45,.24), (.44,.33,.52), (.28,.40,.55))


def Build():
    rows = []
    def Add(name, position, scale, color, solid=True, kind='Box', yaw=0):
        def Fmt(values):
            return ' '.join(f'{v:.7g}' for v in values)
        rows.append(f'object {json.dumps(name)} {kind} {Fmt(position)} 0 {yaw} 0 {Fmt(scale)} {Fmt(color)} 1 "" {int(solid)} 0 0 0 0.5 0.5 0.5')
    sand, dark, white = (.38,.35,.29), (.14,.18,.19), (.72,.73,.66)
    Add('Foundation', (0,-.5,0), (620,1,520), sand)
    for z in (-259,259):
        Add(f'BoundaryZ{z}', (0,3,z), (620,6,2), dark)
        Add(f'BoundaryBandZ{z}', (0,4.5,z), (620,.5,2.03), COLORS[1], False)
    for x in (-309,309):
        Add(f'BoundaryX{x}', (x,3,0), (2,6,516), dark)
        Add(f'BoundaryBandX{x}', (x,4.5,0), (2.03,.5,516), COLORS[1], False)
    # Connected 12 m streets between 48 x 38 m plots. Surface decals have no collision.
    for x in range(-240,241,60):
        Add(f'StreetX{x}', (x,.008,0), (12,.016,516), dark, False)
        Add(f'LineX{x}', (x,.019,0), (.12,.012,514), white, False)
    for z in range(-200,201,50):
        Add(f'StreetZ{z}', (0,.025,z), (616,.014,12), dark, False)
        Add(f'LineZ{z}', (0,.038,z), (614,.012,.12), white, False)
    # 10 x 10 encounter plots. Alternate offset layouts, five readable district colours.
    # Each player starts behind a 3 m shield with two unobstructed exits, not inside geometry.
    for iz in range(10):
        for ix in range(10):
            x, z = -270 + ix*60, -225 + iz*50
            prefix = f'Plot{iz:02}_{ix:02}'
            color = COLORS[iz//2]
            side = 1 if (ix+iz)%2 == 0 else -1
            height = 4 + (ix+2*iz)%3
            Add(prefix+'_Depot', (x,height/2,z+3), (12,height,14), white)
            Add(prefix+'_Fascia', (x,height-.6,z+3), (12.04,.5,14.04), color, False)
            Add(prefix+'_Freight', (x+side*18,1.3,z+12), (8,2.6,3), color)
            Add(prefix+'_VaultCover', (x+side*12,.55,z-12), (7,1.1,1.4), white)
            Add(prefix+'_SpawnShield', (x-side*13,1.5,z-15), (1,3,8), color)
            Add(prefix+'_FlankCover', (x-side*18,.7,z+10), (3,1.4,5), dark)
            Add(prefix+'_SpawnPad', (x-side*20,.02,z-15), (3,.04,3), color, False)
            Add(prefix+'_Spawn', (x-side*20,1.00003,z-15), (.5,.5,.5), white, False, 'PlayerSpawn', 90*side)
    # Four high, distinct landmarks sit in plot centres, not in traversal streets.
    for i,(x,z) in enumerate(((-150,-125),(150,-125),(-150,125),(150,125))):
        Add(f'Beacon{i}', (x,10,z+3), (3,8,3), dark)
        Add(f'BeaconCrown{i}', (x,14.3,z+3), (4,.6,4), COLORS[i], False)
    text = '\n'.join(['HKMAP 5', 'map_name "COPPER BASIN 100 / Industrial Districts"',
                      'lighting -0.65 1 -0.45 1 0.87 0.70 1 0.65 0.76 0.84 0.34 32 0.18 1'] + rows) + '\n'
    assert len(rows) <= 1024 and len(text.encode()) <= 256*1024
    return text


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true', help='verify committed map matches generator without writing')
    args = parser.parse_args()
    text = Build()
    if args.check:
        assert DESTINATION.read_text(encoding='utf-8') == text, 'Regenerate CopperBasin100.hkmap'
    else:
        DESTINATION.write_text(text, encoding='utf-8', newline='\n')
    print(f'Copper Basin 100: 620 x 520; 100 spawns; {text.count(chr(10))-3} objects; {len(text.encode())} bytes')
