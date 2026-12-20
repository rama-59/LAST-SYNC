// 負荷計測用マップとスポーン位置の生成を担当するファイル。

package simulation

import (
	"bytes"
	"fmt"
	"math"
	"math/rand"
	"strconv"
)

const (
	benchmarkMaxPlayers    = 128 // 負荷試験で配置できる最大人数。
	benchmarkEdgeMargin    = 2.0 // 床の端から空ける余白（m）。
	benchmarkCompactRadius = 1.0 // compact プロファイルで全員を散布する円の半径（m）。
	benchmarkGroupRadius   = 3.0 // groups プロファイルで各集団を散布する円の半径（m）。
	benchmarkGroupSize     = 10  // groups プロファイルの1集団あたりの人数。
	// 通常のプレイヤー半身高 1 m に、初期接触を避ける 5 cm を加える。
	benchmarkSpawnHeight = 1.05
)

// benchmarkFlatMap は flat500 指定時に使う 500m 四方の平坦な負荷試験用マップ。
const benchmarkFlatMap = `HKMAP 5
map_name "BenchmarkFlat500"
lighting 0 1 -1 1 1 1 1 1 1 1 0.25 32 0.3 0
object "BenchmarkFloor" Box 0 -0.5 0 0 0 0 500 1 500 0.7 0.7 0.7 1 "" 1 0 0 0 0.5 0.5 0.5
`

// benchmarkFloor はスポーン位置を置く床（Ground Box）の上面範囲。
type benchmarkFloor struct {
	minX, maxX float64 // 床のX方向の範囲。
	minZ, maxZ float64 // 床のZ方向の範囲。
	top        float64 // 床の上面の高さ。
}

// BenchmarkMapSource は明示的な負荷試験用の原文を生成する。入力ファイルは変更しない。
// 通常マップでは配置と照明を保ち、PlayerSpawn だけを置き換える。
func BenchmarkMapSource(source []byte, flat500 bool, profile string, count int, seed int64) ([]byte, error) {
	if count < 1 {
		return nil, fmt.Errorf("benchmark player count must be between 1 and %d", benchmarkMaxPlayers)
	}
	if count > benchmarkMaxPlayers {
		return nil, fmt.Errorf("benchmark player count must be between 1 and %d", benchmarkMaxPlayers)
	}
	switch profile {
	case "compact", "uniform", "groups":
	default:
		return nil, fmt.Errorf("unknown benchmark placement profile %q", profile)
	}
	if flat500 {
		source = []byte(benchmarkFlatMap)
	}
	world, err := ParseMap(source)
	if err != nil {
		return nil, fmt.Errorf("benchmark input map: %w", err)
	}
	floor, err := findBenchmarkFloor(world)
	if err != nil {
		return nil, err
	}
	retained, version := benchmarkWithoutSpawns(source)
	var output bytes.Buffer
	output.Write(retained)
	output.WriteByte('\n')
	random := rand.New(rand.NewSource(seed))
	for index := 0; index < count; index++ {
		x, z := benchmarkSpawnXZ(floor, profile, index, count, random)
		fmt.Fprintf(&output, "object \"BenchmarkSpawn%03d\" PlayerSpawn %.9g %.9g %.9g 0 0 0 0.5 0.5 0.5 1 0 1", index, x, floor.top+benchmarkSpawnHeight, z)
		if version >= 2 {
			output.WriteString(" 0")
		}
		if version >= 3 {
			output.WriteString(" \"\"")
		}
		if version >= 5 {
			output.WriteString(" 0 0 0 0 0.5 0.5 0.5")
		}
		output.WriteByte('\n')
	}
	result := output.Bytes()
	// 返却する原文を実際のパーサーで検証し、途中の形式を起動側へ渡さない。
	if _, err := ParseMap(result); err != nil {
		return nil, fmt.Errorf("benchmark generated map: %w", err)
	}
	return result, nil
}

// findBenchmarkFloor は配置可能な衝突床のうち最大面積を選び、負荷試験用スポーンの範囲にする。
func findBenchmarkFloor(world MapData) (benchmarkFloor, error) {
	var selected benchmarkFloor
	largestArea := 0.0
	for _, object := range world.Objects {
		if object.Type != 0 {
			continue
		}
		if !object.Ground {
			continue
		}
		if !object.Collision {
			continue
		}
		isAxisAligned := true
		for _, angle := range object.RotationDegrees {
			if math.Abs(math.Remainder(float64(angle), 90)) > 0.0001 {
				isAxisAligned = false
			}
		}
		if !isAxisAligned {
			continue
		}

		// 衝突判定と同じ中心・半径を使い、見た目の Scale だけで床端を決めない。
		orientation := rotation(object.RotationDegrees)
		localCenter := Vec3{}
		worldHalf := Vec3{}
		for axis := 0; axis < 3; axis++ {
			localCenter[axis] = object.CollisionCenter[axis] * object.Scale[axis]
			localAxis := Vec3{}
			localAxis[axis] = object.CollisionHalf[axis] * object.Scale[axis]
			worldAxis := rotate(localAxis, orientation)
			for component := 0; component < 3; component++ {
				worldHalf[component] += absolute(worldAxis[component])
			}
		}
		center := add(object.Position, rotate(localCenter, orientation))
		area := float64(worldHalf[0]) * float64(worldHalf[2]) * 4
		if area <= largestArea {
			continue
		}
		largestArea = area
		selected = benchmarkFloor{
			minX: float64(center[0] - worldHalf[0]), maxX: float64(center[0] + worldHalf[0]),
			minZ: float64(center[2] - worldHalf[2]), maxZ: float64(center[2] + worldHalf[2]),
			top: float64(center[1] + worldHalf[1]),
		}
	}
	if largestArea == 0 {
		return benchmarkFloor{}, fmt.Errorf("benchmark map needs an axis-aligned collidable Ground Box")
	}
	// 全プロファイルで同じ有効範囲を使える寸法を要求する。
	minimumWidth := 2 * (benchmarkEdgeMargin + benchmarkGroupRadius)
	if selected.maxX-selected.minX <= minimumWidth {
		return benchmarkFloor{}, fmt.Errorf("benchmark floor X width must exceed %.0f m", minimumWidth)
	}
	if selected.maxZ-selected.minZ <= minimumWidth {
		return benchmarkFloor{}, fmt.Errorf("benchmark floor Z width must exceed %.0f m", minimumWidth)
	}
	return selected, nil
}

// benchmarkSpawnXZ は負荷試験のプロファイル（compact・uniform・groups）に従い、index 番目の出現位置の X・Z を決める。
func benchmarkSpawnXZ(floor benchmarkFloor, profile string, index, count int, random *rand.Rand) (float64, float64) {
	minX, maxX := floor.minX+benchmarkEdgeMargin, floor.maxX-benchmarkEdgeMargin
	minZ, maxZ := floor.minZ+benchmarkEdgeMargin, floor.maxZ-benchmarkEdgeMargin
	if profile == "uniform" {
		return minX + random.Float64()*(maxX-minX), minZ + random.Float64()*(maxZ-minZ)
	}
	// Default の中央にある障害物を避け、密集地点は左下寄りの床上へ置く。
	x := minX + benchmarkGroupRadius + 0.2*(maxX-minX-2*benchmarkGroupRadius)
	z := minZ + benchmarkGroupRadius + 0.2*(maxZ-minZ-2*benchmarkGroupRadius)
	radius := benchmarkCompactRadius
	if profile == "groups" {
		groups := (count + benchmarkGroupSize - 1) / benchmarkGroupSize
		columns := int(math.Ceil(math.Sqrt(float64(groups))))
		rows := (groups + columns - 1) / columns
		group := index / benchmarkGroupSize
		x = minX + benchmarkGroupRadius + (float64(group%columns)+0.5)/float64(columns)*(maxX-minX-2*benchmarkGroupRadius)
		z = minZ + benchmarkGroupRadius + (float64(group/columns)+0.5)/float64(rows)*(maxZ-minZ-2*benchmarkGroupRadius)
		radius = benchmarkGroupRadius
	}
	// 円面積に一様に散布し、中心への偏りと四隅の過大な直径を避ける。
	distance := radius * math.Sqrt(random.Float64())
	angle := random.Float64() * 2 * math.Pi
	return x + distance*math.Cos(angle), z + distance*math.Sin(angle)
}

// パース済み入力のトークン位置を追い、非スポーンの原文は空白・引用もそのまま残す。
// 行単位で判定しないため、複数行の object や引用名中の PlayerSpawn も扱える。
func benchmarkWithoutSpawns(source []byte) ([]byte, int) {
	tokens, _ := mapTokens(source)
	version, _ := strconv.Atoi(tokens[1])
	type span struct{ start, end int }
	spans := make([]span, 0, len(tokens))
	for position := 0; position < len(source); {
		if source[position] <= ' ' {
			position++
			continue
		}
		start := position
		if source[position] == '"' {
			position++
			for position < len(source) {
				value := source[position]
				position++
				if value == '"' {
					break
				}
				if value == '\\' {
					position++
				}
			}
		} else {
			for position < len(source) {
				if source[position] <= ' ' {
					break
				}
				position++
			}
		}
		spans = append(spans, span{start, position})
	}
	firstObject := 4
	if version >= 4 {
		firstObject += 15
	}
	objectTokens := 15
	if version >= 2 {
		objectTokens++
	}
	if version >= 3 {
		objectTokens++
	}
	if version >= 5 {
		objectTokens += 7
	}
	var retained bytes.Buffer
	previousEnd := 0
	for index := firstObject; index < len(tokens); index += objectTokens {
		if tokens[index+2] != "PlayerSpawn" {
			continue
		}
		retained.Write(source[previousEnd:spans[index].start])
		previousEnd = spans[index+objectTokens-1].end
	}
	retained.Write(source[previousEnd:])
	return retained.Bytes(), version
}
