package loadbot

import (
	"container/heap"
	"fmt"
	"math"
	"path/filepath"
	"sort"

	"hkframework/battle/simulation"
)

// PlayMap は全Botで共有する静的衝突形状と、主な歩行床の経路グラフです。
// 読込後は変更せず、Botごとの探索結果だけをPlayRouteへ保存します。
type PlayMap struct {
	Fingerprint  uint64
	field        *simulation.Field
	minX, minZ   float32
	step         float32
	width, depth int
	points       []simulation.Vec3
	walkable     []bool
	edges        []byte
	components   []int
	regions      [][]int
}

// PlayRoute は1体のBotが所有する経路です。ゼロ値から使えます。
type PlayRoute struct {
	points            []simulation.Vec3
	next              int
	goal              int
	retry             int
	selectedGoal      int
	selectedCell      [2]int
	selectedComponent int
}

// LoadPlayMap は出現地点の主な高さを基準に、安全に歩ける地点と隣接関係を一度だけ構築します。
func LoadPlayMap(path string) (*PlayMap, error) {
	world, err := simulation.LoadMap(path)
	if err != nil {
		return nil, err
	}
	body, err := simulation.LoadBody(filepath.Join(filepath.Dir(path), "../Settings/PlayerBody.hksettings"))
	if err != nil {
		return nil, fmt.Errorf("bot player body settings: %w", err)
	}
	result := &PlayMap{Fingerprint: world.Fingerprint(body), field: simulation.BuildField(world, body), step: 1}
	lowX, lowZ, highX, highZ := float32(math.Inf(1)), float32(math.Inf(1)), float32(math.Inf(-1)), float32(math.Inf(-1))
	var heights []float32
	for _, object := range world.Objects {
		if object.Type == simulation.PlayerSpawnObject {
			heights = append(heights, object.Position[1])
		}
		if object.Ground && object.Collision {
			lowX = min(lowX, object.Position[0]-float32(math.Abs(float64(object.Scale[0])))*object.CollisionHalf[0])
			highX = max(highX, object.Position[0]+float32(math.Abs(float64(object.Scale[0])))*object.CollisionHalf[0])
			lowZ = min(lowZ, object.Position[2]-float32(math.Abs(float64(object.Scale[2])))*object.CollisionHalf[2])
			highZ = max(highZ, object.Position[2]+float32(math.Abs(float64(object.Scale[2])))*object.CollisionHalf[2])
		}
	}
	if len(heights) == 0 || !finitePlayPoint(simulation.Vec3{lowX, highX, lowZ}) ||
		!finitePlayPoint(simulation.Vec3{highZ}) || highX <= lowX || highZ <= lowZ {
		return nil, fmt.Errorf("bot map requires player spawns and a walkable floor")
	}
	sort.Slice(heights, func(i, j int) bool { return heights[i] < heights[j] })
	height := heights[len(heights)/2]
	if max(highX-lowX, highZ-lowZ) > 100 {
		result.step = 2
	}
	result.minX, result.minZ = lowX+result.step/2, lowZ+result.step/2
	result.width = int(math.Ceil(float64((highX - lowX) / result.step)))
	result.depth = int(math.Ceil(float64((highZ - lowZ) / result.step)))
	if result.width > 1024 || result.depth > 1024 || result.width*result.depth > 120000 {
		return nil, fmt.Errorf("bot navigation grid exceeds supported map extent")
	}
	count := result.width * result.depth
	result.points = make([]simulation.Vec3, count)
	result.walkable = make([]bool, count)
	result.edges = make([]byte, count)
	for z := 0; z < result.depth; z++ {
		for x := 0; x < result.width; x++ {
			index := z*result.width + x
			point := simulation.Vec3{result.minX + float32(x)*result.step, height, result.minZ + float32(z)*result.step}
			contact := result.field.Move(point, simulation.Vec3{0, -.15, 0})
			result.points[index] = contact.Position
			// 地上経路が斜面の端を平地として横切り、坂の側面に引っかかるのを防ぐ。
			result.walkable[index] = contact.Grounded && !contact.Ceiling &&
				horizontalDistance(point, contact.Position) < .02 &&
				math.Abs(float64(point[1]-contact.Position[1])) < .05 &&
				!result.field.OverlapsBody(contact.Position)
		}
	}
	for index, open := range result.walkable {
		if !open {
			continue
		}
		// 双方向の辺を一度だけ検査します。角の斜め抜けは使いません。
		for _, direction := range []int{0, 2} {
			next := result.neighbor(index, direction)
			if next >= 0 && result.walkable[next] && result.canWalk(result.points[index], result.points[next]) {
				result.edges[index] |= 1 << direction
				result.edges[next] |= 1 << (direction + 1)
			}
		}
	}
	result.buildRegions()
	return result, nil
}

// buildRegions は到達可能な床の集合を起動時に求め、孤立した床への探索を避けます。
func (m *PlayMap) buildRegions() {
	m.components = make([]int, len(m.points))
	for start, open := range m.walkable {
		if !open || m.components[start] != 0 {
			continue
		}
		component := len(m.regions) + 1
		region := []int{start}
		m.components[start] = component
		for head := 0; head < len(region); head++ {
			current := region[head]
			for direction := 0; direction < 4; direction++ {
				if m.edges[current]&(1<<direction) == 0 {
					continue
				}
				next := m.neighbor(current, direction)
				if m.components[next] == 0 {
					m.components[next] = component
					region = append(region, next)
				}
			}
		}
		m.regions = append(m.regions, region)
	}
}

// CanSee はボディ中心から目の高さを足し、地形の壁に遮られない相手だけを可視とします。
func (m *PlayMap) CanSee(from, to simulation.Vec3) bool {
	if m == nil || !finitePlayPoint(from) || !finitePlayPoint(to) {
		return false
	}
	from[1] += m.field.Body.HalfHeight * .5
	to[1] += m.field.Body.HalfHeight * .5
	delta := simulation.Vec3{to[0] - from[0], to[1] - from[1], to[2] - from[2]}
	distance := float32(math.Sqrt(float64(delta[0]*delta[0] + delta[1]*delta[1] + delta[2]*delta[2])))
	return distance < .01 || !m.field.Raycast(from, delta, distance).Found
}

// Direction は地形を避ける水平入力を返します。目的地のYは床面でもボディ中心でも使えます。
func (m *PlayMap) Direction(from, to simulation.Vec3, route *PlayRoute) [3]float32 {
	if m == nil || route == nil || !finitePlayPoint(from) || !finitePlayPoint(to) {
		return [3]float32{}
	}
	goal := to
	goal[1] = from[1]
	distance := horizontalDistance(from, goal)
	if distance < .3 {
		return [3]float32{}
	}
	if distance < 10 && m.canWalk(from, goal) {
		route.points = nil
		route.next, route.retry = 0, 0
		return playDirection(from, goal)
	}
	start := m.startNode(from)
	if start < 0 {
		return [3]float32{}
	}
	component := m.components[start]
	targetCell := m.pointCell(to)
	if route.selectedComponent != component || route.selectedCell != targetCell {
		route.selectedGoal = m.reachableGoal(to, component)
		route.selectedCell, route.selectedComponent = targetCell, component
	}
	goalIndex := route.selectedGoal
	route.retry--
	offRoute := route.next < len(route.points) && horizontalDistance(from, route.points[route.next]) > m.step*4
	if route.retry <= 0 && (route.next >= len(route.points) || route.goal != goalIndex || offRoute) {
		route.goal, route.retry, route.next = goalIndex, 8, 0
		route.points = m.findPath(from, goalIndex)
	}
	for route.next < len(route.points) && horizontalDistance(from, route.points[route.next]) < .65 {
		route.next++
	}
	if route.next >= len(route.points) {
		return [3]float32{}
	}
	// 先の角まで安全に歩けるときだけ短絡し、格子の直角旋回を減らします。
	for next := min(route.next+4, len(route.points)-1); next > route.next; next-- {
		if m.canWalk(from, route.points[next]) {
			route.next = next
			break
		}
	}
	return playDirection(from, route.points[route.next])
}

// canWalk はカプセルが端まで進め、足場を保つ短い区間だけを許可します。
func (m *PlayMap) canWalk(from, to simulation.Vec3) bool {
	distance := horizontalDistance(from, to)
	if distance > 12 {
		return false
	}
	steps := max(1, int(math.Ceil(float64(distance))))
	step := simulation.Vec3{(to[0] - from[0]) / float32(steps), 0, (to[2] - from[2]) / float32(steps)}
	position := from
	for i := 0; i < steps; i++ {
		contact := m.field.Move(position, step)
		if !contact.Grounded || contact.Ceiling || math.Abs(float64(contact.Position[1]-from[1])) >= .4 {
			return false
		}
		position = contact.Position
	}
	return horizontalDistance(position, to) < .03 && m.field.Move(position, simulation.Vec3{}).Grounded
}

// closest は指定位置の近くの歩行可能な格子点を選びます。
func (m *PlayMap) closest(point simulation.Vec3) int {
	x := max(0, min(m.width-1, int(math.Round(float64((point[0]-m.minX)/m.step)))))
	z := max(0, min(m.depth-1, int(math.Round(float64((point[2]-m.minZ)/m.step)))))
	best, distance := -1, float32(math.Inf(1))
	for dz := -4; dz <= 4; dz++ {
		for dx := -4; dx <= 4; dx++ {
			nx, nz := x+dx, z+dz
			if nx < 0 || nz < 0 || nx >= m.width || nz >= m.depth {
				continue
			}
			index := nz*m.width + nx
			d := horizontalDistance(point, m.points[index])
			if m.walkable[index] && d < distance {
				best, distance = index, d
			}
		}
	}
	return best
}

// pointCell は目的地の移動を格子単位で検出し、同じ床候補の再検索を抑えます。
func (m *PlayMap) pointCell(point simulation.Vec3) [2]int {
	return [2]int{
		int(math.Floor(float64((point[0] - m.minX) / m.step))),
		int(math.Floor(float64((point[2] - m.minZ) / m.step))),
	}
}

// startNode は現在位置から実際に歩ける近傍点を選び、薄い壁の反対側へ接続しません。
func (m *PlayMap) startNode(from simulation.Vec3) int {
	start := m.closest(from)
	if start >= 0 && m.canWalk(from, m.points[start]) {
		return start
	}
	cell := m.pointCell(from)
	best, distance := -1, float32(math.Inf(1))
	for z := max(0, cell[1]-3); z <= min(m.depth-1, cell[1]+3); z++ {
		for x := max(0, cell[0]-3); x <= min(m.width-1, cell[0]+3); x++ {
			index := z*m.width + x
			d := horizontalDistance(from, m.points[index])
			if m.walkable[index] && d < distance && m.canWalk(from, m.points[index]) {
				best, distance = index, d
			}
		}
	}
	return best
}

// reachableGoal は建物内部や孤立床の代わりに、同じ連結成分の目的地に最も近い床を返します。
// 広い探索は目的地の格子または出発成分が変わったときだけDirectionから呼びます。
func (m *PlayMap) reachableGoal(to simulation.Vec3, component int) int {
	nearest := m.closest(to)
	if nearest >= 0 && m.components[nearest] == component {
		return nearest
	}
	best, distanceSquared := -1, float32(math.Inf(1))
	for _, index := range m.regions[component-1] {
		point := m.points[index]
		dx, dz := point[0]-to[0], point[2]-to[2]
		squared := dx*dx + dz*dz
		if squared < distanceSquared {
			best, distanceSquared = index, squared
		}
	}
	return best
}

// neighbor は境界を越えない東西南北の隣接点を返します。
func (m *PlayMap) neighbor(index, direction int) int {
	switch direction {
	case 0:
		if index%m.width+1 < m.width {
			return index + 1
		}
	case 1:
		if index%m.width > 0 {
			return index - 1
		}
	case 2:
		if index/m.width+1 < m.depth {
			return index + m.width
		}
	case 3:
		if index/m.width > 0 {
			return index - m.width
		}
	}
	return -1
}

type playVisit struct {
	previous int
	cost     float32
}
type playCandidate struct {
	index int
	score float32
}
type playFrontier []playCandidate

func (h playFrontier) Len() int           { return len(h) }
func (h playFrontier) Less(i, j int) bool { return h[i].score < h[j].score }
func (h playFrontier) Swap(i, j int)      { h[i], h[j] = h[j], h[i] }
func (h *playFrontier) Push(value any)    { *h = append(*h, value.(playCandidate)) }
func (h *playFrontier) Pop() any {
	old := *h
	value := old[len(old)-1]
	*h = old[:len(old)-1]
	return value
}

// findPath は共有グラフを変更せず、A*で目的地までの経路を求めます。
func (m *PlayMap) findPath(from simulation.Vec3, goal int) []simulation.Vec3 {
	start := m.startNode(from)
	if start < 0 || goal < 0 || goal >= len(m.points) || m.components[start] != m.components[goal] {
		return nil
	}
	frontier := &playFrontier{{index: start}}
	visits := map[int]playVisit{start: {previous: -1}}
	for frontier.Len() > 0 {
		current := heap.Pop(frontier).(playCandidate).index
		if current == goal {
			var path []simulation.Vec3
			for current >= 0 {
				path = append(path, m.points[current])
				current = visits[current].previous
			}
			for left, right := 0, len(path)-1; left < right; left, right = left+1, right-1 {
				path[left], path[right] = path[right], path[left]
			}
			return path
		}
		for direction := 0; direction < 4; direction++ {
			if m.edges[current]&(1<<direction) == 0 {
				continue
			}
			next := m.neighbor(current, direction)
			cost := visits[current].cost + m.step
			old, known := visits[next]
			if known && old.cost <= cost {
				continue
			}
			visits[next] = playVisit{previous: current, cost: cost}
			heap.Push(frontier, playCandidate{index: next, score: cost + horizontalDistance(m.points[next], m.points[goal])})
		}
	}
	return nil
}

// horizontalDistance は水平面上の距離を返します。
func horizontalDistance(a, b simulation.Vec3) float32 {
	return float32(math.Hypot(float64(a[0]-b[0]), float64(a[2]-b[2])))
}

// playDirection は通常プレイヤーと同じ長さ1以下の移動入力を作ります。
func playDirection(from, to simulation.Vec3) [3]float32 {
	distance := horizontalDistance(from, to)
	if distance < .001 {
		return [3]float32{}
	}
	// 5Hzの意思決定間に目的地を通り越さないよう、最後の1mで速度を落とします。
	scale := max(distance, 1)
	return [3]float32{(to[0] - from[0]) / scale, 0, (to[2] - from[2]) / scale}
}

// finitePlayPoint はNaNや無限大の経路要求を拒否します。
func finitePlayPoint(point simulation.Vec3) bool {
	for _, value := range point {
		if math.IsNaN(float64(value)) || math.IsInf(float64(value), 0) {
			return false
		}
	}
	return true
}
