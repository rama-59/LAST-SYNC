"""100人BR「Shale Delta」の地形と、互いに見通せない開始地点を再生成する。"""
import argparse
import math
import random
from functools import lru_cache
from pathlib import Path

from GenerateSkirmishMaps import Layout

ROOT = Path(__file__).resolve().parents[2]
DEST = ROOT / "Data/Maps/ShaleDelta100.hkmap"
PALETTE = ((.43, .48, .32), (.28, .32, .30), (.58, .51, .37), (.45, .43, .34))


def radius(angle):
    """In は方位角。Out は外周の入り江と岬を含む半径の比率。"""
    return .947 + .026 * math.sin(5*angle) + .018 * math.cos(9*angle) + .011 * math.sin(15*angle)


def inside(x, z, margin):
    """In は地上座標と余白。Out は崖から内側の配置可能域に収まるか。"""
    u, v = x/300, z/250
    return (abs(u)**3 + abs(v)**3)**(1/3) < radius(math.atan2(v, u)) - margin/215


def creek(z):
    """In は南北の位置。Out は谷底を横切る枯れ川の東西位置。"""
    return 39*math.sin(z/38) + 19*math.cos(z/21)


def terrain(rng):
    """In は固定シードの乱数。Out は土台・外周・高台・曲がった岩棚を持つ地形。"""
    world = Layout("SHALE DELTA 100 / The Dry River", PALETTE)
    world.box("Foundation", (0, -.5, 0), (620, 1, 520), PALETTE[0])
    vertices = []
    for i in range(72):
        a = math.tau*i/72
        c, s = math.cos(a), math.sin(a)
        r = radius(a) / (abs(c)**3 + abs(s)**3)**(1/3)
        vertices.append((300*r*c, 250*r*s))
    world.boundary(vertices, 11)
    # 細かな曲線をつなぐ。地表の色分けに衝突は付けない。
    for i, z in enumerate(range(-250, 250, 10)):
        x, end = creek(z), creek(z+10)
        angle = math.degrees(math.atan2(end-x, 10))
        world.box(f"Riverbed{i}", ((x+end)/2, .008 + .001*(i%2), z+5),
                  (10 + 2*math.cos(z/16), .012, math.hypot(end-x, 10)+3),
                  (.63, .56, .39), (0, angle, 0), False)
    # 5組の尾根は両端から登れる。坂とその出入口を岩の生成範囲から除外する。
    terraces = [(193, 108, 47, 6), (113, -142, -32, 5), (218, -47, 14, 4),
                (77, 43, -59, 5), (32, 184, 71, 4)]
    reserved = []
    for i, (x, z, yaw, h) in enumerate(terraces):
        world.terrace(f"Overlook{i}", x, z, 14, 17, h, yaw, h*3.4)
        for side in (-1, 1):
            for k in range(-1, 2):
                d = k*(h*3.4 + 11)
                reserved.append((side*(x+d*math.sin(math.radians(yaw))),
                                 side*(z+d*math.cos(math.radians(yaw)))))
    # 複数の短い層を折り曲げて崖を作り、崖同士の間を歩けるようにする。
    centers, tops = [], []
    for _ in range(16000):
        if len(centers) >= 250:
            break
        x, z = rng.uniform(-280, 280), rng.uniform(-235, 235)
        if not inside(x, z, 18) or any(math.hypot(x-u, z-v) < 27 for u, v in reserved):
            continue
        if any(math.hypot(x-u, z-v) < 20.8 for u, v in centers):
            continue
        angle = rng.uniform(-175, 175)
        count = rng.choice((1, 2, 2, 3))
        bend = rng.choice((-1, 1)) * rng.uniform(21, 52)
        w, h = rng.uniform(5.0, 10.5), rng.uniform(3.6, 9.4)
        shade = rng.choice(((.39, .38, .32), (.32, .37, .35), (.49, .40, .30))) if z < 35 else rng.choice(((.29, .36, .35), (.36, .43, .40)))
        parts = []
        for j in range(count):
            t = j-(count-1)/2
            yaw = angle + bend*t
            u = x + 9*t*math.sin(math.radians(angle + bend*t/2))
            v = z + 9*t*math.cos(math.radians(angle + bend*t/2))
            parts.append((u, v, yaw, h*rng.uniform(.78, 1.15)))
        if any(abs(u-creek(v)) < 8 for u, v, _, _ in parts):
            continue
        index = len(centers)
        centers.append((x, z))
        for j, (u, v, yaw, height) in enumerate(parts):
            world.box(f"Ridge{index}_{j}", (u, height/2, v), (w, height, 12.5), shade, (0, yaw, 0))
        u, v, _, top = max(parts, key=lambda a: a[3])
        tops.append((u, top, v))
    return world, tops


def footprints(world):
    """In は配置済みの箱。Out は地面上の空きと視線を確認する回転長方形。"""
    for name, _, (x, y, z), (pitch, yaw, _), (w, h, d), _, solid in world.objects:
        if not solid or name == "Foundation" or y-h/2 > 2:
            continue
        a = math.radians(yaw)
        yield (x, z, math.cos(a), math.sin(a), w/2, d/2, pitch == 0 and y+h/2 > 2)


def free(x, z, boxes):
    """In は座標と箱の一覧。Out は周囲に移動用の余白があるか。"""
    for u, v, c, s, w, d, _ in boxes:
        dx, dz = x-u, z-v
        if abs(dx*c-dz*s) < w+2.8 and abs(dx*s+dz*c) < d+2.8:
            return False
    return True


def occluded(a, b, boxes):
    """In は2つの候補と岩壁。Out は線分と箱が交差するかを分離軸で判定した結果。"""
    dx, dz = b[0]-a[0], b[1]-a[1]
    for x, z, c, s, w, d, _ in boxes:
        u, v = x-a[0], z-a[1]
        if abs(u*dz-v*dx) > w*abs(c*dz+s*dx) + d*abs(s*dz-c*dx):
            continue
        if abs((2*u-dx)*c-(2*v-dz)*s) <= 2*w+abs(dx*c-dz*s) and \
           abs((2*u-dx)*s+(2*v-dz)*c) <= 2*d+abs(dx*s+dz*c):
            return True
    return False


def starting_points(world, rng):
    """In は地形と乱数。Out は最低間隔を確保し、全組で直接見通せない100地点。"""
    boxes = list(footprints(world))
    walls = [box for box in boxes if box[-1]]
    candidates = []
    for _ in range(15000):
        x, z = rng.randrange(-285, 286), rng.randrange(-235, 236)
        if inside(x, z, 13) and free(x, z, boxes):
            candidates.append((x, z))
    chosen = []
    nearest = {p: math.inf for p in candidates}
    for i in range(100):
        if not candidates:
            raise ValueError(f"出現地点が不足しています ({i})")
        p = max(candidates, key=nearest.get)
        chosen.append(p)
        candidates = [q for q in candidates if math.dist(p, q) >= 26 and occluded(p, q, walls)]
        for q in candidates:
            nearest[q] = min(nearest[q], math.dist(q, p))
    rng.shuffle(chosen)
    return chosen


@lru_cache(None)
def plant_size(asset):
    """In は同梱したKenney Nature Kitのモデル名。Out はOBJの高さと底の位置。"""
    data = (ROOT / f"Data/Models/Portfolio/nature/{asset}.obj").read_text(encoding="utf-8")
    ys = [float(line.split()[2]) for line in data.splitlines() if line.startswith("v ")]
    return max(ys)-min(ys), min(ys)


def build():
    """Out はマップ配布制限内のHKMAP 5本文。樹木は岩の上だけに置く。"""
    rng = random.Random(72846)
    world, tops = terrain(rng)
    for i, (x, z) in enumerate(starting_points(world, rng)):
        yaw = math.degrees(math.atan2(-x, -z))
        world.objects.append((f"Spawn{i}", "PlayerSpawn", (x, 1.00003, z), (0, yaw, 0),
                              (.5, .5, .5), (1, 0, 1), False))
    lines = ["HKMAP 5", f'map_name "{world.name}"', "lighting -0.53 1 -0.36 1 .92 .78 1 .68 .79 .91 .38 34 .17 1"]

    def numbers(values):
        """In は座標等の数値。Out はHKMAP形式の文字列。"""
        return " ".join(f"{v:.7g}" for v in values)

    for name, kind, p, r, size, color, solid in world.objects:
        lines.append(f'object "{name}" {kind} {numbers(p)} {numbers(r)} {numbers(size)} {numbers(color)} 1 "" {int(solid)} 0 0 0 .5 .5 .5')
    rng.shuffle(tops)
    for i, (x, y, z) in enumerate(tops[:min(156, 1024-len(world.objects))]):
        asset, height = rng.choice((("tree_oak", 9), ("tree_small", 6), ("plant_bushDetailed", 2)))
        extent, low = plant_size(asset)
        scale = height*rng.uniform(.75, 1.35)/extent
        p = (x, y-low*scale-.08, z)
        lines.append(f'object "Grove{i}" Model {numbers(p)} 0 {rng.randrange(360)} 0 {numbers([scale]*3)} 1 1 1 1 '
                     f'"Data/Models/Portfolio/nature/{asset}.obj" 0 0 0 0 .5 .5 .5')
    result = "\n".join(lines) + "\n"
    if len(lines)-3 > 1024 or len(result.encode()) > 256*1024:
        raise ValueError("マップ配布上限を超えました")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="書き込まずに生成結果を比較する")
    args = parser.parse_args()
    content = build()
    if args.check:
        if DEST.read_text(encoding="utf-8") != content:
            raise SystemExit("ShaleDelta100.hkmap を再生成してください")
    else:
        DEST.write_text(content, encoding="utf-8", newline="\n")
    print(f"Shale Delta 100: {len(content.splitlines())-3} objects, {len(content.encode())} bytes")
