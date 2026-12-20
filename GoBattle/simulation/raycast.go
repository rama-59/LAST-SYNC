// プレイヤーに対するレイ判定と過去状態の参照を担当するファイル。

package simulation

import "math"

// PlayerBody はプレイヤーの当たり判定カプセルの半径と半高（m）。
type PlayerBody struct{ Radius, HalfHeight float32 }

// Valid は衝突計算が対応する有限の寸法かを確認する。半高が半径未満のカプセルは作れない。
func (body PlayerBody) Valid() bool {
	if !finite(body.Radius) {
		return false // 半径が NaN・無限大。
	}
	if !finite(body.HalfHeight) {
		return false // 半高が NaN・無限大。
	}
	// 以下の上下限は扱う体寸法の制約。命中判定に余白を足す値ではない。
	if body.Radius < .05 {
		return false // 半径が小さすぎる（5cm 未満）。
	}
	if body.Radius > 2 {
		return false // 半径が大きすぎる（2m 超）。
	}
	if body.HalfHeight < .1 {
		return false // 半高が小さすぎる（10cm 未満）。
	}
	if body.HalfHeight > 5 {
		return false // 半高が大きすぎる（5m 超）。
	}
	return body.HalfHeight >= body.Radius
}

// Hit はレイ判定の結果。
type Hit struct {
	Found    bool    // 何かに当たったなら true。
	ClientID uint32  // 当たったプレイヤーのクライアントID（マップ命中なら 0）。
	Distance float32 // 始点から命中点までの距離。
	Point    Vec3    // 命中点。
}

// ClampRewind は要求した巻き戻し量を 0 から上限の範囲へ制限する。両引数の単位は Tick。
func ClampRewind(requested, maximum float32) float32 {
	// 不正な要求を最大巻き戻しとして扱わず、巻き戻しなしにする。
	if !finite(requested) {
		return 0
	}
	// 比較できない上限では過去へ戻す量を決められない。
	if !finite(maximum) {
		return 0
	}
	// 負の巻き戻しで未来の状態を参照しない。
	if requested < 0 {
		return 0
	}
	// 上限 0 は巻き戻し無効。負の上限でも過去参照を行わない。
	if maximum <= 0 {
		return 0
	}
	if requested < maximum {
		return requested
	}
	return maximum
}

// rayBox は各軸の進入・退出距離の共通区間を求める。direction は正規化済みを前提とする。
// 箱の内部から出る射線は距離 0 の命中として返す。
func rayBox(origin, direction, center, half Vec3, maximum float32) (float32, bool) {
	near, far := float32(0), maximum
	for axis := 0; axis < 3; axis++ {
		minimum, upper := center[axis]-half[axis], center[axis]+half[axis]
		// 面と平行なら割り算を避ける。この軸で箱の外にいれば、その先も交差しない。
		if math.Abs(float64(direction[axis])) <= .000001 {
			if origin[axis] < minimum {
				return 0, false
			}
			if origin[axis] > upper {
				return 0, false // この軸で箱の外にいて、平行に進むので交差しない。
			}
			continue
		}
		first := (minimum - origin[axis]) / direction[axis]
		second := (upper - origin[axis]) / direction[axis]
		// 射線が負方向でも、進入と退出の順番を同じにする。
		if first > second {
			first, second = second, first
		}
		if first > near {
			near = first
		}
		if second < far {
			far = second
		}
		// 軸ごとの区間に共通部分がないため、残る軸を調べても命中しない。
		if near > far {
			return 0, false
		}
	}
	return near, near <= maximum
}

// 既存 LagCompensation のプレイヤー命中形状は AABB。移動用 Capsule とは別。
// レイキャスト化では旧弾半径 0.15 を加算せず、一本の線として判定する。
// 静的マップは Field.Raycast で別に調べ、server.fire が距離を比較して壁越しの命中を防ぐ。
// RaycastPlayers は履歴上の生存者から最も近い命中候補を返す。ここでは HP を変更しない。
func RaycastPlayers(origin, direction Vec3, maximum float32, history *History,
	referenceTick float64, shooterID uint32, body PlayerBody) Hit {
	// 過去位置の根拠がないので、現在位置を推測して命中させない。
	if history == nil {
		return Hit{}
	}
	// 無効な寸法で当たり判定を作らない。
	if !body.Valid() {
		return Hit{}
	}
	// 以下で射線・射程・参照 Tick を検査し、不正な数値を距離比較へ持ち込まない。
	if !validVector(origin) {
		return Hit{}
	}
	if !validVector(direction) {
		return Hit{}
	}
	if !finite(maximum) {
		return Hit{}
	}
	if maximum < 0 {
		return Hit{}
	}
	if math.IsNaN(referenceTick) {
		return Hit{}
	}
	if math.IsInf(referenceTick, 0) {
		return Hit{}
	}
	squared := direction[0]*direction[0] + direction[1]*direction[1] + direction[2]*direction[2]
	if !finite(squared) {
		return Hit{}
	}
	// 長さ 0 の方向は正規化できず、射線も定義できない。
	if squared <= 0 {
		return Hit{}
	}
	// 方向の大きさに依存しないよう正規化し、Distance をワールドの長さ単位に揃える。
	length := float32(math.Sqrt(float64(squared)))
	for axis := range direction {
		direction[axis] /= length
	}
	closest := Hit{}
	for _, id := range history.ClientIDs() {
		// 射線の開始点にいる射手自身を対象から外す。
		if id == shooterID {
			continue
		}
		sample, ok := history.At(id, referenceTick)
		// この相手の参照状態が得られないため、次の候補へ進む。
		if !ok {
			continue
		}
		// その参照時刻に死亡している相手には命中させない。
		if !sample.Alive {
			continue
		}
		center, target := body.Posture(sample.Position, sample.CrouchStep)
		distance, found := rayBox(origin, direction, center,
			Vec3{target.Radius, target.HalfHeight, target.Radius}, maximum)
		if !found {
			continue
		}
		if closest.Found {
			// 遠い候補は採用しない。同距離は ClientIDs の昇順で先に見つけた相手を保持する。
			if distance >= closest.Distance {
				continue
			}
		}
		closest = Hit{Found: true, ClientID: id, Distance: distance}
		for axis := range closest.Point {
			closest.Point[axis] = origin[axis] + direction[axis]*distance
		}
	}
	return closest
}
