// プレイヤーの移動と身体設定を担当するファイル。

package simulation

import (
	"fmt"
	"math"
	"os"
	"strconv"
	"strings"

	"hkframework/battle/protocol"
)

// DefaultBody は既存クライアントのカプセル寸法を返す。HalfHeight は全高の半分。
func DefaultBody() PlayerBody { return PlayerBody{Radius: .4, HalfHeight: 1} }

// 既存クライアントと同じ寸法を使う。失敗時の既定値と理由を両方返す。
// LoadBody は共通の体寸法ファイルを起動時に読む。エラー時の既定値は成功を意味しない。
// main はエラーを確認して起動を止め、クライアントと異なる寸法で接続させない。
func LoadBody(path string) (PlayerBody, error) {
	defaults := DefaultBody()
	data, err := os.ReadFile(path)
	if err != nil {
		return defaults, err
	}
	tokens := strings.Fields(string(data))
	// ヘッダーを読む前に長さを確認し、途中で切れたファイルを拒否する。
	if len(tokens) < 2 {
		return defaults, fmt.Errorf("incomplete player body settings")
	}
	// 別形式を数値設定として解釈すると体寸法が食い違うため拒否する。
	if tokens[0] != "HKPLAYERBODY_SETTINGS" {
		return defaults, fmt.Errorf("invalid player body signature")
	}
	// 未知の版の並びを推測して読み進めない。
	if tokens[1] != "1" {
		return defaults, fmt.Errorf("unsupported player body version")
	}
	body := defaults
	for index := 2; index < len(tokens); index += 2 {
		// キーに対応する値がない。途中まで読めても設定全体を失敗にする。
		if index+1 == len(tokens) {
			return defaults, fmt.Errorf("player body value missing")
		}
		key := tokens[index]
		if key != "capsule_radius" {
			// この共通ファイルでは寸法以外のキーを読み飛ばす。戦闘設定 JSON の未知キー拒否とは別の仕様。
			if key != "capsule_half_height" {
				continue
			}
		}
		value, err := strconv.ParseFloat(tokens[index+1], 32)
		if err != nil {
			return defaults, err
		}
		if key == "capsule_radius" {
			body.Radius = float32(value)
		} else {
			body.HalfHeight = float32(value)
		}
	}
	// 負の寸法や扱えない大きさを衝突形状に渡さない。
	if !body.Valid() {
		return defaults, fmt.Errorf("player body dimensions outside supported range")
	}
	return body, nil
}

// クライアントと同じく斜め移動でも姿勢ごとの最高速度を超えさせない。
const maximumMoveLength float32 = 1

// limitMove は水平入力の長さを上限内に収めた入力を返す。
// 改造したクライアントが巨大な値を送っても、正規の入力を超える速度で動けないようにする。
func limitMove(_move [3]float32) [3]float32 {
	// float32 の 2 乗は大きな値で溢れるため、float64 で長さを計算する
	moveX := float64(_move[0])
	moveZ := float64(_move[2])
	lengthSquared := moveX*moveX + moveZ*moveZ
	maximumSquared := float64(maximumMoveLength) * float64(maximumMoveLength)

	// 数値として扱えない入力は動かさない
	if math.IsNaN(lengthSquared) || math.IsInf(lengthSquared, 0) {
		_move[0] = 0
		_move[2] = 0
		return _move
	}

	// 上限以内ならそのまま使う
	if lengthSquared <= maximumSquared {
		return _move
	}

	// 向きを保ったまま、長さだけを上限に縮める
	scale := float64(maximumMoveLength) / math.Sqrt(lengthSquared)
	_move[0] = float32(moveX * scale)
	_move[2] = float32(moveZ * scale)
	return _move
}

// Motion はプレイヤー1人の移動状態。
type Motion struct {
	Position             Vec3    // 位置。
	VerticalVelocity     float32 // 垂直速度（m/s）。
	Grounded             bool    // 接地しているなら true。
	CrouchStep           uint8   // 足元を固定した屈伸の進行度（0～12）。
	Crouching, Sprinting bool    // 姿勢は立位基準の位置と別に保持する。
	Initialized          bool    // 初期位置の接地補正を済ませたなら true。
}

// CrouchWeight は立位としゃがみの両端で速度がゼロになる補間率を返す。
func CrouchWeight(step float32) float32 {
	t := min(max(step/protocol.CrouchTicks, 0), 1)
	return t * t * (3 - 2*t)
}

// Posture は足元を固定したまま、姿勢に合った中心と寸法に変換する。
func (body PlayerBody) Posture(position Vec3, step float32) (Vec3, PlayerBody) {
	if step > 0 {
		low := max(body.Radius, body.HalfHeight*protocol.CrouchHeightRatio)
		height := body.HalfHeight + (low-body.HalfHeight)*CrouchWeight(step)
		position[1] -= body.HalfHeight - height
		body.HalfHeight = height
	}
	return position, body
}

// canVault は進行方向の低い障害物と、その上の通過空間を確認する。
// 通常のジャンプ軌道と衝突解決を使い、壁の反対側へ直接座標を移さない。
func (field *Field) canVault(position, move Vec3) bool {
	forward := multiply(move, protocol.VaultReach/magnitude(move))
	if !field.OverlapsBody(add(position, forward)) {
		return false
	}
	// 前方に床が重なるだけの上り坂は歩いて通過する。
	walk := field.Move(position, forward)
	offset := subtract(walk.Position, add(position, forward))
	if absolute(offset[0]) < .001 && absolute(offset[2]) < .001 {
		return false
	}
	up := Vec3{0, protocol.VaultClearance, 0}
	top := add(position, up)
	rise := field.Move(position, up)
	if rise.Ceiling || magnitude(subtract(rise.Position, top)) > .001 {
		return false
	}
	across := field.Move(top, forward)
	return magnitude(subtract(across.Position, add(top, forward))) < .001
}

// Simulation::ApplyPlayerCommandToTransform と同じ順序。
// 空中でも重力を進めるため、入力がない Tick も server.fixedUpdate が補完入力を渡す。
// Apply は入力 1 Tick 分を自身の移動状態へ反映する。delta の単位は秒で、サーバーは固定 1/60 を渡す。
func (motion *Motion) Apply(command protocol.Command, delta float32, field *Field) {
	// 不正な時間幅で位置・速度を汚染しない。状態を変更する前に戻る。
	if !finite(delta) {
		return
	}
	// 時間を逆行させたり、時間が進まない呼出しでジャンプを発生させたりしない。
	if delta <= 0 {
		return
	}
	// 最初の入力前に接地を調べ、初回ジャンプや床へのめり込み補正の基準を作る。
	if !motion.Initialized {
		probe := field.Move(motion.Position, Vec3{})
		motion.Position = probe.Position
		motion.Grounded = probe.Grounded
		motion.Initialized = true
	}
	move := limitMove(command.Move)
	move[1] = 0
	motion.Crouching = command.Buttons&protocol.ButtonCrouch != 0 || (motion.CrouchStep > 0 && field.OverlapsBody(motion.Position))
	// 高さはサーバーが毎Tick決める。低い天井の下では立位に移らない。
	if motion.Crouching {
		if motion.CrouchStep < protocol.CrouchTicks {
			motion.CrouchStep++
		}
	} else if motion.CrouchStep > 0 {
		motion.CrouchStep--
	}
	motion.Sprinting = !motion.Crouching && command.Buttons&protocol.ButtonSprint != 0 && magnitude(move) > .01
	speed := float32(5)
	switch {
	case motion.Crouching:
		speed = protocol.CrouchSpeed
	case motion.Sprinting:
		speed = protocol.SprintSpeed
	case command.Buttons&protocol.ButtonAim != 0:
		speed = protocol.AimSpeed
	}
	if !motion.Crouching && (command.Buttons&protocol.ButtonJump != 0 || (motion.Grounded && motion.Sprinting && field.canVault(motion.Position, move))) {
		// ジャンプは接地時だけ。空中の押下で上昇速度を再設定しない。
		if motion.Grounded {
			motion.VerticalVelocity = 5.5
			motion.Grounded = false
		}
	}
	motion.VerticalVelocity += -9.81 * delta
	if motion.VerticalVelocity < -50 {
		motion.VerticalVelocity = -50
	}
	moveScale := speed * delta
	// 入力が動かすのは X/Z。Y はサーバーの重力・ジャンプ速度から計算する。
	displacement := Vec3{move[0] * moveScale, motion.VerticalVelocity * delta, move[2] * moveScale}
	// 格子と箱は共有し、姿勢ごとの寸法だけをローカルな値に反映する。
	localField := *field
	center, body := field.Body.Posture(motion.Position, float32(motion.CrouchStep))
	localField.Body = body
	contact := localField.Move(center, displacement)
	motion.Position = contact.Position
	motion.Position[1] += field.Body.HalfHeight - body.HalfHeight
	motion.Grounded = contact.Grounded
	// 接地で落下速度を消す。上昇中の速度まで消すとジャンプ開始を妨げる。
	if contact.Grounded {
		if motion.VerticalVelocity < 0 {
			motion.VerticalVelocity = 0
		}
	}
	// 天井では上向き速度だけを消し、次の Tick から重力で降下させる。
	if contact.Ceiling {
		if motion.VerticalVelocity > 0 {
			motion.VerticalVelocity = 0
		}
	}
}
