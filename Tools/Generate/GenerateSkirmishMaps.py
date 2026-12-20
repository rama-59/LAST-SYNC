"""岩場の迂回路と二方向の斜面を持つTDMマップを再生成する。"""

import argparse
import json
import math
import subprocess
import tempfile
from pathlib import Path


class Layout:
    """描画と衝突が同じ箱を使う、再現可能なマップを組み立てる。"""

    def __init__(self, name, palette):
        """In name, palette は表示名と配色。Out 新しい配置を初期化する。"""
        self.name = name
        self.palette = palette
        self.objects = []
        self.ramps = []

    def box(self, name, position, scale, color, rotation=(0, 0, 0), solid=True):
        """In は箱の見た目と衝突指定。Out 同じ寸法の箱を配置へ追加する。"""
        self.objects.append((name, "Box", position, rotation, scale, color, solid))

    def pair(self, name, position, scale, color, yaw=0, solid=True):
        """In は片側の箱。Out 中心に対して半回転した同じ遮蔽を両陣地へ置く。"""
        x, y, z = position
        for side in (1, -1):
            self.box(f"{name}_{side}", (side * x, y, side * z), scale, color,
                     (0, yaw + (180 if side < 0 else 0), 0), solid)

    def ridge(self, name, x, z, width, depth, height, yaw):
        """In は岩塊の位置と寸法。Out 角をずらした岩の層と対称側を置く。"""
        # 装飾だけ大きくせず、射線を遮る形と見た目を一致させる。
        self.pair(name + "Base", (x, height * .35, z), (width, height * .7, depth),
                  self.palette[1], yaw)
        self.pair(name + "Upper", (x + .3, height * .75, z - .25),
                  (width * .80, height * .5, depth * .86), self.palette[2], yaw + 13)
        self.pair(name + "Stratum", (x, height * .32, z),
                  (width + .06, .10, depth + .06), self.palette[3], yaw)

    def boundary(self, vertices, height=5.5):
        """In は閉じた輪郭の頂点。Out 隙間のない折れ曲がった崖を置く。"""
        for index, (a, b) in enumerate(zip(vertices, vertices[1:] + vertices[:1])):
            dx, dz = b[0] - a[0], b[1] - a[1]
            length = math.hypot(dx, dz)
            yaw = math.degrees(math.atan2(dx, dz))
            center = ((a[0] + b[0]) / 2, height / 2, (a[1] + b[1]) / 2)
            self.box(f"Cliff_{index}", center, (1.8, height, length + 1.4),
                     self.palette[1], (0, yaw, 0))
            self.box(f"CliffLayer_{index}", (center[0], height * .65, center[2]),
                     (1.9, .20, length + 1.4), self.palette[3], (0, yaw, 0))

    def terrace(self, name, x, z, width, depth, height, yaw, run):
        """In は高台と坂の寸法。Out 高台と南北両端から上れる斜面を対で置く。"""
        angle = math.radians(yaw)

        def position(lx, ly, lz, side):
            """In は高台内の座標と対称側。Out ワールド座標へ変換する。"""
            return (side * (x + lx * math.cos(angle) + lz * math.sin(angle)), ly,
                    side * (z - lx * math.sin(angle) + lz * math.cos(angle)))

        for side in (1, -1):
            heading = yaw + (180 if side < 0 else 0)
            self.box(f"{name}Deck_{side}", position(0, height / 2, 0, side),
                     (width, height, depth), self.palette[2], (0, heading, 0))
            # 板厚を高さへ含めて、坂の下端を床下、上端を高台と同じ高さへ合わせる。
            for end in (-1, 1):
                slope = math.atan2(height + .08, run)
                middle = end * (depth / 2 + run / 2 - .16)
                thickness = .22
                cy = (height - .08) / 2 - thickness / (2 * math.cos(slope))
                length = math.hypot(run, height + .08)
                pitch = end * math.degrees(slope)
                self.box(f"{name}Ramp_{side}_{end}", position(0, cy, middle, side),
                         (width * .72, thickness, length), self.palette[2],
                         (pitch, heading, 0))
                start = position(0, 1.00003, end * (depth / 2 + run + .9), side)
                target = position(0, height + 1.00003, end * (depth / 2 - .6), side)
                self.ramps.append((start, target))
            # 中央への覗き込みには遮蔽を使い、反対側からも接近できる。
            self.box(f"{name}Cover_{side}", position(-width / 2 + .55, height + .7, 0, side),
                     (1.1, 1.4, depth * .5), self.palette[1], (0, heading + 9, 0))

    def spawns(self, points):
        """In は西陣営の候補。Out 東西を交互に記録して同じ保護ポケットを置く。"""
        for index, (x, z) in enumerate(points):
            for side in (1, -1):
                name = f"Spawn_{index}_{'West' if side == 1 else 'East'}"
                p = (x * side, 1.00003, z * side)
                self.objects.append((name, "PlayerSpawn", p, (0, 90 * side, 0),
                                     (.5, .5, .5), (1, 0, 1), False))
                tint = (.28, .60, .66) if side == 1 else (.88, .53, .29)
                self.box(name + "Pad", (p[0], .012, p[2]), (2.3, .024, 2.3), tint, solid=False)

    def save(self, destination):
        """In は保存先。Out HKMAP 5をUTF-8とLFで書く。"""
        def numbers(values):
            """In は数値列。Out 再現可能な桁数の文字列を返す。"""
            return " ".join(f"{value:.7g}" for value in values)

        lines = ["HKMAP 5", f'map_name "{self.name}"',
                 "lighting -0.55 1 -0.4 1 0.89 0.75 1 0.62 0.76 0.89 0.35 30 0.16 1"]
        for name, kind, p, r, s, color, solid in self.objects:
            lines.append(f'object "{name}" {kind} {numbers(p)} {numbers(r)} {numbers(s)} '
                         f'{numbers(color)} 1 "" {int(solid)} 0 0 0 0.5 0.5 0.5')
        destination.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
        print(f"{destination.name}: {len(self.objects)} objects, "
              f"{sum(o[-1] for o in self.objects)} colliders, 8 spawns, {len(self.ramps)} ramps")


def ember_ravine():
    """Out 1v1～4v4用の短い分岐と低い岩棚を持つ峡谷マップを返す。"""
    colors = ((.42, .33, .25), (.33, .24, .19), (.56, .39, .26), (.72, .51, .31))
    m = Layout("EMBER RAVINE / Split Rock Pass", colors)
    m.box("BasinFloor", (0, -.5, 0), (68, 1, 52), colors[0])
    vertices = [(-31, -13), (-26, -22), (-11, -23), (2, -20), (19, -23), (30, -15),
                (32, -3), (31, 13), (26, 22), (11, 23), (-2, 20), (-19, 23), (-30, 15), (-32, 3)]
    m.boundary(vertices)
    # 中央の岩で横断射線を切り、両端のずれた岩が外周の直線射線も分断する。
    m.ridge("CenterCrag", 1.8, -3, 5.8, 8.0, 4.6, -24)
    m.ridge("BendRock", 14.5, -7.5, 4.8, 7.0, 3.4, 28)
    m.ridge("OuterRock", 17.5, 16, 4.6, 4.0, 3.0, -17)
    m.ridge("SpawnShield", 23, 0, 2.8, 6.2, 3.0, 18)
    m.ridge("BackPocket", 24, -12, 2.7, 4.0, 2.5, -31)
    m.terrace("Lookout", 1, 13.0, 6.0, 4.8, 2.0, 72, 7.3)
    # 細い地層は床の模様であり、接触や狙撃を邪魔する透明な衝突は持たない。
    for i, (x, z, yaw) in enumerate(((8, -1, 38), (16, 5, 65), (21, 12, 24))):
        m.pair(f"GroundSeam_{i}", (x, .016, z), (.16, .022, 6.0), colors[3], yaw, False)
    m.spawns([(-27, 1), (-26, -8), (-26, 16), (-28, 6)])
    return m


def tidal_terrace():
    """Out 1v1～4v4用の二段の岩棚と曲がった回遊路を持つ海岸マップを返す。"""
    colors = ((.58, .62, .58), (.27, .36, .37), (.45, .52, .48), (.72, .73, .58))
    m = Layout("TIDAL TERRACE / Weathered Coast", colors)
    m.box("CoastalFloor", (0, -.5, 0), (84, 1, 66), colors[0])
    vertices = [(-39, -14), (-33, -27), (-18, -30), (-3, -26), (12, -29), (29, -26), (38, -13),
                (39, 14), (33, 27), (18, 30), (3, 26), (-12, 29), (-29, 26), (-38, 13)]
    m.boundary(vertices, 6)
    m.ridge("SplitSpire", 2.2, -4, 6.0, 9.0, 5.0, 32)
    m.ridge("MiddleRock", 14, -5, 5.8, 6.6, 3.5, -28)
    m.ridge("OuterBend", 24, 16, 6.0, 5.2, 3.4, 32)
    m.ridge("SpawnShield", 29, 0, 2.8, 8, 3.2, -14)
    m.ridge("PocketShield", 29, -16, 4.5, 3.8, 3.0, 25)
    # 湾の両端から斜めに上がり、中央の岩の間を見下ろす。崖沿いには別の迂回路を残す。
    m.terrace("UpperShelf", 15, 9.5, 8.0, 7.0, 3.0, -37, 10)
    m.ridge("TerraceScreen", 0.5, 21, 4.0, 7.2, 3.6, 18)
    m.ridge("Cove", 16.5, 22, 7.5, 3.5, 2.8, -23)
    m.ridge("Reef", 6, -14, 3.6, 6.5, 2.6, 53)
    # 地面の潮筋を斜めに走らせ、規則的な格子の印象を避ける。
    for i, (x, z, yaw, length) in enumerate(((10, 3, 35, 7), (20, -14, -42, 6), (30, 7, 65, 4))):
        m.pair(f"TideMark_{i}", (x, .013, z), (.2, .02, length), colors[3], yaw, False)
    m.spawns([(-34, 0), (-33, -10), (-31, 20), (-35, 7)])
    return m


# Go側の実際のカプセル移動と射線判定で生成結果を確認する。GUIの見栄えは別途確認する。
GO_CHECK = r'''
package main

import (
    "encoding/json"
    "fmt"
    "math"
    "os"
    "path/filepath"
    "sort"
    p "hkframework/battle/protocol"
    s "hkframework/battle/simulation"
)

type CheckMap struct { Name string; Ramps [][2]s.Vec3 }

// distance は In の2点について、Out として水平距離を返す。
func distance(a, b s.Vec3) float64 {
    return math.Hypot(float64(a[0]-b[0]), float64(a[2]-b[2]))
}

// require は In の検証条件が偽なら処理を終了する。
func require(ok bool, text string) { if !ok { panic(text) } }

// walk は In の2点を通常速度で結び、Out に終点の移動状態を返す。
func walk(field *s.Field, a, b s.Vec3) s.Motion {
    motion := s.Motion{Position:a}
    for i:=0; i<600; i++ {
        length:=distance(motion.Position,b)
        if length<.09 { return motion }
        v:=s.Vec3{float32(float64(b[0]-motion.Position[0])/length),0,float32(float64(b[2]-motion.Position[2])/length)}
        motion.Apply(p.Command{Move:v},1.0/60,field)
    }
    panic(fmt.Sprint("歩行不能 ",a," -> ",b," 到達点 ",motion.Position))
}

// verify は In のマップを読み、出現・往復坂道・地上経路・射線を実装の衝突で検証する。
func verify(spec CheckMap) {
    world,err:=s.LoadMap(filepath.Join("..","Data","Maps",spec.Name+".hkmap"))
    require(err==nil,fmt.Sprint(err))
    body,err:=s.LoadBody("../Data/Settings/PlayerBody.hksettings")
    require(err==nil,fmt.Sprint(err))
    field:=s.BuildField(world,body)
    var spawns []s.Vec3
    for _,o:=range world.Objects {
        if o.Type!=s.PlayerSpawnObject { continue }
        a:=field.Move(o.Position,s.Vec3{})
        require(a.Grounded && !a.Ceiling && !field.OverlapsBody(a.Position) &&
            distance(a.Position,o.Position)<.001 && math.Abs(float64(a.Position[1]-o.Position[1]))<.05,
            "出現地点が埋まっている "+o.Name)
        spawns=append(spawns,o.Position)
    }
    require(len(spawns)==8,"8人分の出現地点が必要")
    enemyPairs:=0
    for _,a:=range spawns { for _,b:=range spawns {
        if a[0]*b[0]>=0 { continue }
        from:=a;from[1]+=.65
        hit:=field.Raycast(from,s.Vec3{b[0]-a[0],0,b[2]-a[2]},float32(distance(a,b)))
        require(hit.Found,"敵陣の出現地点が直接見える")
        enemyPairs++
    }}
    for _,r:=range spec.Ramps {
        up:=walk(field,r[0],r[1]);down:=walk(field,up.Position,r[0])
        require(up.Grounded && down.Grounded && math.Abs(float64(up.Position[1]-r[1][1]))<.12 &&
            math.Abs(float64(down.Position[1]-r[0][1]))<.12,"坂道の高度が不正")
    }
    // 1m間隔の地上グラフを、実際のMoveで結ぶ。壁越しや高台下の接続を認めない。
    nodes:=map[[2]int]s.Vec3{}
    for x:=-39;x<=39;x++ { for z:=-30;z<=30;z++ {
        v:=s.Vec3{float32(x),1.00003,float32(z)};a:=field.Move(v,s.Vec3{})
        if a.Grounded && !a.Ceiling && !field.OverlapsBody(a.Position) && distance(v,a.Position)<.001 &&
            math.Abs(float64(v[1]-a.Position[1]))<.05 { nodes[[2]int{x,z}]=a.Position }
    }}
    near:=func(v s.Vec3) [2]int {
        key:=[2]int{};best:=math.Inf(1)
        for k,n:=range nodes { d:=distance(n,v);if d<best {
            a:=field.Move(v,s.Vec3{n[0]-v[0],0,n[2]-v[2]})
            if distance(a.Position,n)<.01 {best=d;key=k}
        }}
        require(best<1.5,fmt.Sprint("地上経路へ接続できない ",v));return key
    }
    start:=near(spawns[0]);cost:=map[[2]int]int{start:0};queue:=[][2]int{start}
    for index:=0;index<len(queue);index++ {
        from:=queue[index]
        for _,d:=range [][2]int{{-1,0},{1,0},{0,-1},{0,1}} {
            to:=[2]int{from[0]+d[0],from[1]+d[1]};if _,ok:=cost[to];ok { continue }
            v,ok:=nodes[to];if !ok {continue}
            a:=field.Move(nodes[from],s.Vec3{float32(d[0]),0,float32(d[1])})
            if distance(a.Position,v)>.01 || math.Abs(float64(a.Position[1]-v[1]))>.05 {continue}
            cost[to]=cost[from]+1;queue=append(queue,to)
        }
    }
    targets:=append([]s.Vec3{},spawns...);for _,r:=range spec.Ramps {targets=append(targets,r[0])}
    for _,v:=range targets {_,ok:=cost[near(v)];require(ok,fmt.Sprint("分断された動線 ",v))}
    var sight []float64
    for key:=range cost {
        if key[0]%3!=0 || key[1]%3!=0 {continue}
        v:=nodes[key];v[1]+=.65
        for degrees:=0;degrees<360;degrees+=15 {
            a:=float64(degrees)*math.Pi/180
            h:=field.Raycast(v,s.Vec3{float32(math.Cos(a)),0,float32(math.Sin(a))},100)
            if h.Found {sight=append(sight,float64(h.Distance))}
        }
    }
    sort.Float64s(sight)
    fmt.Printf("%s: 出現8点・敵陣射線%d方向遮蔽・坂道%d本往復・地上%d点接続・初期陣地間%d m・地上射線中央値%.1f m/P95 %.1f m\n",
        spec.Name,enemyPairs,len(spec.Ramps),len(cost),cost[near(spawns[1])],sight[len(sight)/2],sight[len(sight)*95/100])
}

// main は In の検証仕様を読み、Out として検証結果を標準出力へ返す。
func main() {
    raw,err:=os.ReadFile(os.Args[1]);require(err==nil,fmt.Sprint(err))
    var maps []CheckMap;require(json.Unmarshal(raw,&maps)==nil,"検証仕様が不正")
    for _,spec:=range maps {verify(spec)}
}
'''


def verify(root, layouts):
    """In はリポジトリと生成配置。Out Goの移動・射線検証を一時ファイルで実行する。"""
    with tempfile.TemporaryDirectory(prefix="hk-skirmish-") as directory:
        directory = Path(directory)
        source = directory / "Check.go"
        specification = directory / "Checks.json"
        source.write_text(GO_CHECK, encoding="utf-8")
        specification.write_text(json.dumps([{"Name": Path(name).stem, "Ramps": layout.ramps}
                                              for name, layout in layouts]), encoding="utf-8")
        subprocess.run(["go", "run", str(source), str(specification)], cwd=root / "GoBattle", check=True)


def main():
    """In は任意の出力ルート。Out 対象の2枚だけを生成する。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--verify", action="store_true", help="Goの移動・射線判定でも検証する")
    args = parser.parse_args()
    args.root = args.root.resolve()
    destination = args.root / "Data" / "Maps"
    destination.mkdir(parents=True, exist_ok=True)
    layouts = (("EmberRavine.hkmap", ember_ravine()), ("TidalTerrace.hkmap", tidal_terrace()))
    for filename, layout in layouts:
        layout.save(destination / filename)
    if args.verify:
        verify(args.root, layouts)


if __name__ == "__main__":
    main()
