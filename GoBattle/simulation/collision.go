// 衝突判定に使うベクトル演算と幾何処理を担当するファイル。

package simulation

import (
	"math"
	"sort"

	"github.com/go-gl/mathgl/mgl32"
)

// collisionEpsilon は衝突計算で 0 と見なす微小値。
const collisionEpsilon float32 = .00001

// walkableNormalY は床と見なす法線Y成分の下限（cos50°、傾斜50度以内を歩ける）。
const walkableNormalY float32 = .64278760968

// groundSnap は段差や坂で接地を保つために下方向へ吸着させる距離（m）。
const groundSnap float32 = .15

// float32 の演算と既存の配列表現を維持し、ベクトル演算を mathgl に集約する。
func add(a, b Vec3) Vec3 {
	return Vec3(mgl32.Vec3(a).Add(mgl32.Vec3(b)))
}

// subtract は a - b を返す。
func subtract(a, b Vec3) Vec3 {
	return Vec3(mgl32.Vec3(a).Sub(mgl32.Vec3(b)))
}

// multiply は a を scale 倍したベクトルを返す。
func multiply(a Vec3, scale float32) Vec3 {
	return Vec3(mgl32.Vec3(a).Mul(scale))
}

// dot は内積を返す。
func dot(a, b Vec3) float32 {
	return mgl32.Vec3(a).Dot(mgl32.Vec3(b))
}

// magnitude はベクトルの長さを返す。
func magnitude(a Vec3) float32 {
	return mgl32.Vec3(a).Len()
}

// absolute は絶対値を返す。
func absolute(value float32) float32 { return float32(math.Abs(float64(value))) }

// clamp は value を low〜high の範囲に収める。
func clamp(value, low, high float32) float32 {
	if value < low {
		return low
	}
	if value > high {
		return high
	}
	return value
}

// quaternion は回転を表す (x, y, z, w)。
type quaternion [4]float32

// rotation はマップの度数法の姿勢を、C++ と同じ合成順の正規化 quaternion に変換する。
func rotation(degrees Vec3) quaternion {
	const radians float32 = 3.14159265358979323846 / 180
	pitch, yaw, roll := degrees[0]*radians*.5, degrees[1]*radians*.5, degrees[2]*radians*.5
	sp, cp := float32(math.Sin(float64(pitch))), float32(math.Cos(float64(pitch)))
	sy, cy := float32(math.Sin(float64(yaw))), float32(math.Cos(float64(yaw)))
	sr, cr := float32(math.Sin(float64(roll))), float32(math.Cos(float64(roll)))
	q := quaternion{cy*sp*cr + sy*cp*sr, sy*cp*cr - cy*sp*sr, cy*cp*sr - sy*sp*cr, cy*cp*cr + sy*sp*sr}
	length := float32(math.Sqrt(float64(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3])))
	for axis := range q {
		q[axis] /= length
	}
	return q
}

// rotate はベクトル v を回転 q で回す。
func rotate(v Vec3, q quaternion) Vec3 {
	// q * v * inverse(q)。q は BuildField で正規化してある。
	t := Vec3{2 * (q[1]*v[2] - q[2]*v[1]), 2 * (q[2]*v[0] - q[0]*v[2]), 2 * (q[0]*v[1] - q[1]*v[0])}
	return Vec3{v[0] + q[3]*t[0] + q[1]*t[2] - q[2]*t[1], v[1] + q[3]*t[1] + q[2]*t[0] - q[0]*t[2], v[2] + q[3]*t[2] + q[0]*t[1] - q[1]*t[0]}
}

// staticBox はマップ上の動かない衝突箱（回転付き）。
type staticBox struct {
	center   Vec3       // 箱の中心（ワールド座標）。
	half     Vec3       // 箱の各軸の半分の大きさ（ローカル座標）。
	rotation quaternion // 箱の回転。
	inverse  quaternion // rotation の逆回転（ワールド→ローカル変換用）。
	ground   bool       // 床（Ground）指定なら true。上向き面に乗ったとき接地として扱う。
	minimum  Vec3       // 回転後の箱を包む AABB の最小点（格子検索用）。
	maximum  Vec3       // 回転後の箱を包む AABB の最大点（格子検索用）。
}

// 格子内の候補順も C++ と揃える。押し出しを適用する順番で接触結果が変わるため。
type Field struct {
	Body     PlayerBody       // プレイヤーのカプセル寸法。
	boxes    []staticBox      // 移動判定用の箱（極端に薄い箱は除外済み）。
	rayBoxes []staticBox      // 射線判定用の箱（マップの登録順を保持）。
	grid     map[[3]int][]int // 格子座標→boxes の添字一覧。移動判定の候補絞り込みに使う。
	global   []int            // 格子に登録しきれない巨大な箱の添字。常に候補に含める。
}

// cell は 4 units 幅の格子座標。負座標でも境界を揃えるため、0 方向への切捨てではなく床関数を使う。
func cell(value float32) int { return int(math.Floor(float64(value / 4))) }

// BuildField はマップから移動用・射線用の衝突形状を起動時に作る。以後の判定は Field を読み取る。
func BuildField(world MapData, body PlayerBody) *Field {
	field := &Field{Body: body, grid: make(map[[3]int][]int)}
	for _, object := range world.Objects {
		// 出現地点は位置の目印であり、移動や弾を遮る物体ではない。
		if object.Type == PlayerSpawnObject {
			continue
		}
		// マップ編集で衝突なしにした装飾物は、移動・射線の両方から除外する。
		if !object.Collision {
			continue
		}
		box := staticBox{center: object.Position, rotation: rotation(object.RotationDegrees), ground: object.Ground}
		box.inverse = quaternion{-box.rotation[0], -box.rotation[1], -box.rotation[2], box.rotation[3]}
		centerOffset := Vec3{}
		for axis := 0; axis < 3; axis++ {
			box.half[axis] = absolute(object.Scale[axis]) * object.CollisionHalf[axis]
			centerOffset[axis] = object.CollisionCenter[axis] * object.Scale[axis]
		}
		box.center = add(box.center, rotate(centerOffset, box.rotation))
		// 射線は移動用の微小Collider除外に依存させず、C++の登録順を保つ。
		field.rayBoxes = append(field.rayBoxes, box)
		// いずれかの軸が極端に薄い形状は、移動時の不安定な押出しを避けて除外する。
		if box.half[0] <= collisionEpsilon {
			continue
		}
		if box.half[1] <= collisionEpsilon {
			continue
		}
		if box.half[2] <= collisionEpsilon {
			continue
		}
		// 回転した箱を包む AABB は格子検索専用。精密判定には回転を保った箱を使う。
		worldHalf := Vec3{}
		for axis := 0; axis < 3; axis++ {
			localAxis := Vec3{}
			localAxis[axis] = box.half[axis]
			worldAxis := rotate(localAxis, box.rotation)
			for component := 0; component < 3; component++ {
				worldHalf[component] += absolute(worldAxis[component])
			}
		}
		box.minimum, box.maximum = subtract(box.center, worldHalf), add(box.center, worldHalf)
		index := len(field.boxes)
		field.boxes = append(field.boxes, box)
		low, high := [3]int{}, [3]int{}
		for axis := 0; axis < 3; axis++ {
			low[axis], high[axis] = cell(box.minimum[axis]), cell(box.maximum[axis])
		}
		count := int64(high[0]-low[0]+1) * int64(high[1]-low[1]+1) * int64(high[2]-low[2]+1)
		// 巨大な物体で格子登録数を膨らませない。常時候補へ入れる別リストへ移す。
		if count > 4096 {
			field.global = append(field.global, index)
			continue
		}
		for x := low[0]; x <= high[0]; x++ {
			for y := low[1]; y <= high[1]; y++ {
				for z := low[2]; z <= high[2]; z++ {
					key := [3]int{x, y, z}
					field.grid[key] = append(field.grid[key], index)
				}
			}
		}
	}
	return field
}

// candidates は移動区間を体の半寸法で広げた範囲から候補を集める。精密な接触判定は後で行う。
func (field *Field) candidates(start, end Vec3) []int {
	low, high := [3]int{}, [3]int{}
	half := Vec3{field.Body.Radius, field.Body.HalfHeight, field.Body.Radius}
	for axis := 0; axis < 3; axis++ {
		minimum, maximum := start[axis], end[axis]
		if minimum > maximum {
			minimum, maximum = maximum, minimum
		}
		low[axis], high[axis] = cell(minimum-half[axis]), cell(maximum+half[axis])
	}
	visited := make([]bool, len(field.boxes))
	var result []int
	include := func(index int) {
		// 複数セルにまたがる同じ箱を重複処理し、押出し順や回数を変えない。
		if visited[index] {
			return
		}
		visited[index] = true
		result = append(result, index)
	}
	for _, index := range field.global {
		include(index)
	}
	for x := low[0]; x <= high[0]; x++ {
		for y := low[1]; y <= high[1]; y++ {
			for z := low[2]; z <= high[2]; z++ {
				for _, index := range field.grid[[3]int{x, y, z}] {
					include(index)
				}
			}
		}
	}
	return result
}

// closestSegmentBox は箱のローカル座標で、線分と箱の最近点・距離の二乗を求める。
// 箱の面をまたぐ位置で線分を分割し、各区間の二次式の最小値を調べる。
func closestSegmentBox(start, end, half Vec3) (Vec3, Vec3, float32) {
	direction := subtract(end, start)
	breakpoints := []float32{0, 1}
	for axis := 0; axis < 3; axis++ {
		// この軸でほぼ動かない線分は面を横切らない。小さい値で割る処理も避ける。
		if absolute(direction[axis]) <= collisionEpsilon {
			continue
		}
		for _, boundary := range []float32{-half[axis], half[axis]} {
			ratio := (boundary - start[axis]) / direction[axis]
			// 線分外の交点は不要。端点 0/1 は最初から候補にある。
			if ratio <= 0 {
				continue
			}
			if ratio >= 1 {
				continue
			}
			breakpoints = append(breakpoints, ratio)
		}
	}
	sort.Slice(breakpoints, func(i, j int) bool { return breakpoints[i] < breakpoints[j] })
	unique := breakpoints[:1]
	for _, value := range breakpoints[1:] {
		if absolute(value-unique[len(unique)-1]) > collisionEpsilon {
			unique = append(unique, value)
		}
	}
	bestDistance, bestRatio := float32(math.MaxFloat32), float32(0)
	evaluate := func(ratio float32) {
		point := add(start, multiply(direction, ratio))
		box := Vec3{}
		for axis := 0; axis < 3; axis++ {
			box[axis] = clamp(point[axis], -half[axis], half[axis])
		}
		delta := subtract(point, box)
		distance := dot(delta, delta)
		if distance < bestDistance {
			bestDistance, bestRatio = distance, ratio
		}
	}
	for index := 0; index+1 < len(unique); index++ {
		low, high := unique[index], unique[index+1]
		middle := add(start, multiply(direction, (low+high)*.5))
		quadraticA, quadraticB := float32(0), float32(0)
		for axis := 0; axis < 3; axis++ {
			boundary := float32(0)
			if middle[axis] < -half[axis] {
				boundary = -half[axis]
			} else if middle[axis] > half[axis] {
				boundary = half[axis]
			} else {
				// 箱の範囲内にある軸は距離への寄与が 0 なので、二次式へ加えない。
				continue
			}
			quadraticA += direction[axis] * direction[axis]
			quadraticB += direction[axis] * (start[axis] - boundary)
		}
		evaluate(low)
		evaluate(high)
		// 距離が変化する区間では内部の極小点も確認する。ほぼ定数なら端点の評価だけでよい。
		if quadraticA > collisionEpsilon {
			evaluate(clamp(-quadraticB/quadraticA, low, high))
		}
	}
	segmentPoint := add(start, multiply(direction, bestRatio))
	boxPoint := Vec3{}
	for axis := 0; axis < 3; axis++ {
		boxPoint[axis] = clamp(segmentPoint[axis], -half[axis], half[axis])
	}
	return segmentPoint, boxPoint, bestDistance
}

// capsuleBox は移動用カプセルのめり込みを調べ、ワールド座標の押出し方向と深さを返す。
func capsuleBox(position Vec3, body PlayerBody, box staticBox) (Vec3, float32, bool) {
	segmentHalf := body.HalfHeight - body.Radius
	bottom := rotate(subtract(add(position, Vec3{0, -segmentHalf, 0}), box.center), box.inverse)
	top := rotate(subtract(add(position, Vec3{0, segmentHalf, 0}), box.center), box.inverse)
	point, boxPoint, distanceSquared := closestSegmentBox(bottom, top, box.half)
	// 中心線と箱が半径以上離れていれば、押し出すめり込みはない。
	if distanceSquared >= body.Radius*body.Radius {
		return Vec3{}, 0, false
	}
	normal := Vec3{}
	penetration := float32(0)
	if distanceSquared > collisionEpsilon {
		distance := float32(math.Sqrt(float64(distanceSquared)))
		normal = multiply(subtract(point, boxPoint), 1/distance)
		penetration = body.Radius - distance
	} else {
		// 中心線が箱の内部にあると差ベクトルを正規化できない。最寄りの面を出口として選ぶ。
		distances := []float32{point[0] + box.half[0], box.half[0] - point[0], point[1] + box.half[1], box.half[1] - point[1], point[2] + box.half[2], box.half[2] - point[2]}
		nearest := 0
		for index := 1; index < len(distances); index++ {
			if distances[index] < distances[nearest] {
				nearest = index
			}
		}
		normal[nearest/2] = -1
		if nearest%2 == 1 {
			normal[nearest/2] = 1
		}
		penetration = body.Radius + distances[nearest]
	}
	normal = rotate(normal, box.rotation)
	normal = multiply(normal, 1/magnitude(normal))
	return normal, penetration, true
}

// MovementResult は移動とめり込み解消の結果。
type MovementResult struct {
	Position Vec3 // 解消後の位置。
	Grounded bool // 床に接地したなら true。
	Ceiling  bool // 天井に当たったなら true。
}

// OverlapsBody は指定位置の身体が静的衝突形状へめり込むかを調べる。
// Move の押出しが相殺される狭い場所も、個々の衝突形状との重なりで拒否する。
func (field *Field) OverlapsBody(position Vec3) bool {
	for _, index := range field.candidates(position, position) {
		_, penetration, hit := capsuleBox(position, field.Body, field.boxes[index])
		if hit && penetration > collisionEpsilon {
			return true
		}
	}
	return false
}

// resolve は候補順にめり込みを解消する。一つの押出しで別の接触が生じるため最大 4 回反復する。
func (field *Field) resolve(position Vec3, candidates []int) MovementResult {
	result := MovementResult{Position: position}
	for iteration := 0; iteration < 4; iteration++ {
		resolved := false
		for _, index := range candidates {
			box := field.boxes[index]
			normal, distance, hit := capsuleBox(result.Position, field.Body, box)
			// 接触していない候補は状態を変えず、次の物体を調べる。
			if !hit {
				continue
			}
			// ごく小さいめり込みへの押出しを繰り返して振動させない。
			if distance <= collisionEpsilon {
				continue
			}
			walkable := false
			if box.ground {
				if normal[1] >= walkableNormalY {
					walkable = true
				}
			}
			// Ground 指定かつ傾斜 50 度以内なら床。横へ滑らせず上方向へ押し出す。
			if walkable {
				result.Grounded = true
				distance /= normal[1]
				normal = Vec3{0, 1, 0}
			} else if normal[1] <= -walkableNormalY {
				// 下向きの面は天井接触として記録し、呼出し側が上昇速度を止める。
				result.Ceiling = true
			} else if normal[1] > 0 {
				// 登れない急斜面では押出しを水平方向にして、壁を登る移動を防ぐ。
				horizontal := float32(math.Sqrt(float64(normal[0]*normal[0] + normal[2]*normal[2])))
				if horizontal > collisionEpsilon {
					normal = Vec3{normal[0] / horizontal, 0, normal[2] / horizontal}
					distance /= horizontal
				}
			}
			result.Position = add(result.Position, multiply(normal, distance))
			resolved = true
		}
		// この周回で解消すべき接触がなければ、反復しても位置は変わらない。
		if !resolved {
			break
		}
	}
	return result
}

// Move は変位を細分して衝突を解決する。入力位置を変更せず、位置と接地・天井接触を値で返す。
func (field *Field) Move(start, displacement Vec3) MovementResult {
	result := MovementResult{Position: add(start, displacement)}
	// 遮蔽物がないので、変位を加えた結果だけを返せる。
	if len(field.boxes) == 0 {
		return result
	}
	steps := int(math.Ceil(float64(magnitude(displacement) / (field.Body.Radius * .5))))
	// 変位 0 でも初期接地やめり込みを確認するため、判定は一度行う。
	if steps < 1 {
		steps = 1
	}
	// 大きな変位でも一回の更新処理が無制限に増えないよう、既存実装と同じ上限を設ける。
	if steps > 64 {
		steps = 64
	}
	step := multiply(displacement, 1/float32(steps))
	queryEnd := add(add(start, displacement), Vec3{0, -groundSnap, 0})
	candidates := field.candidates(start, queryEnd)
	position := start
	for index := 0; index < steps; index++ {
		contact := field.resolve(add(position, step), candidates)
		position = contact.Position
		result.Grounded = result.Grounded || contact.Grounded
		result.Ceiling = result.Ceiling || contact.Ceiling
		// 下降・水平移動では 0.15 units 下へ接地を探す。上昇中に行うとジャンプを床へ引き戻す。
		if displacement[1] <= 0 {
			snap := field.resolve(add(position, Vec3{0, -groundSnap, 0}), candidates)
			// 下方にも歩ける床がなければ、仮のスナップ位置を採用しない。
			if !snap.Grounded {
				continue
			}
			// 接地補助は縦方向だけ。壁への押出しで X/Z が変わる候補は採用しない。
			if absolute(snap.Position[0]-position[0]) > collisionEpsilon {
				continue
			}
			if absolute(snap.Position[2]-position[2]) > collisionEpsilon {
				continue
			}
			position = snap.Position
			result.Grounded = true
			result.Ceiling = result.Ceiling || snap.Ceiling
		}
	}
	result.Position = position
	return result
}
