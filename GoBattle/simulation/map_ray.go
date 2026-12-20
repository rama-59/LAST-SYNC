// マップ形状に対するレイ判定を担当するファイル。

package simulation

// 見た目が球やモデルでも、既存サーバーは編集済みの OBB で射線を遮る。
// Raycast は起動時に構築した静的マップから最寄りの遮蔽物を返す。プレイヤー履歴は扱わない。
func (field *Field) Raycast(origin, direction Vec3, maximum float32) Hit {
	// 不正な座標・方向・射程は未命中として返し、衝突計算へ流さない。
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
	length := magnitude(direction)
	if !finite(length) {
		return Hit{}
	}
	// 方向がない射線は正規化できない。距離 0 の接触とは区別する。
	if length <= 0 {
		return Hit{}
	}
	direction = multiply(direction, 1/length)
	closest := Hit{}
	for _, box := range field.rayBoxes {
		// 箱の逆回転で射線をローカル座標へ移し、軸に沿った箱として判定する。回転は距離を変えない。
		localOrigin := rotate(subtract(origin, box.center), box.inverse)
		localDirection := rotate(direction, box.inverse)
		distance, found := rayBox(localOrigin, localDirection, Vec3{}, box.half, maximum)
		// この箱とは交差しないだけなので、他の箱の確認は続ける。
		if !found {
			continue
		}
		if closest.Found {
			// 最寄りの遮蔽物を保つ。同距離ならマップ登録順を維持する。
			if distance >= closest.Distance {
				continue
			}
		}
		closest = Hit{Found: true, Distance: distance, Point: add(origin, multiply(direction, distance))}
	}
	return closest
}
