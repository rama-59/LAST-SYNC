// 射撃情報の通信データと妥当性検証を担当するファイル。

package protocol

import (
	"errors"
	"math"
)

// ErrTrace は弾道データの形式が不正なときに返す。
var ErrTrace = errors.New("invalid shot trace")

// Trace は量子化前の一発分の弾道。
type Trace struct {
	ShotID    uint32     // 射撃の通し番号。
	ShooterID uint32     // 射撃者のクライアントID。
	Tick      uint32     // 射撃したTick。
	Origin    [3]float32 // 弾道の始点（銃口・視点）。
	Endpoint  [3]float32 // 弾道の終点（着弾点または射程端）。
	Kind      byte       // 0: miss, 1: world, 2: player
}

// valid は確定射線の ID・命中種別・有限座標・射程を検査する。ゼロ距離の命中は有効。
func (trace Trace) valid() bool {
	if trace.ShotID == 0 {
		return false // 射撃ID 0 は無効。
	}
	if trace.ShooterID == 0 {
		return false // 射撃者ID 0 は無効。
	}
	// 0=ミス、1=壁、2=相手以外は拒否する。ミスの端点を着弾として描かせない。
	if trace.Kind > 2 {
		return false // 未定義の弾道種別。
	}
	var squared float32
	for axis := 0; axis < 3; axis++ {
		if !finite(trace.Origin[axis]) {
			return false // 始点に NaN・無限大が含まれている。
		}
		if !finite(trace.Endpoint[axis]) {
			return false // 終点に NaN・無限大が含まれている。
		}
		delta := trace.Endpoint[axis] - trace.Origin[axis]
		squared += delta * delta
	}
	// 300 units の射程に float32 の微小誤差分だけ余裕を持たせる。命中形状を広げる許容差ではない。
	return math.Sqrt(float64(squared)) <= float64(float32(300.01))
}

// EncodeTrace は始点と確定端点を一つの 37 byte 通知へ詰め、別々の通知の順序逆転を避ける。
