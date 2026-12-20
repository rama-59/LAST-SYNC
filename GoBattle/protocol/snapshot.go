// プレイヤー状態のスナップショットと妥当性検証を担当するファイル。

package protocol

import (
	"encoding/binary"
	"math"
)

// MaxPlayers は一つのバトルサーバーに入れるプレイヤー数の上限。
const MaxPlayers = 20

// PlayerState はサーバーが管理するプレイヤー1人分の完全な状態。
type PlayerState struct {
	ClientID              uint32     // クライアントID。
	ObjectID              uint32     // ワールド内オブジェクトID。
	Position              [3]float32 // 位置（m）。
	Yaw                   float32    // 視点の水平角（度）。
	Pitch                 float32    // 視点の垂直角（度）。
	HP                    uint16     // 体力（0〜MaxHP）。
	LifeState             byte       // 0=生存、1=死亡。
	RespawnRemainingMS    uint32     // 復活までの残り時間（ms、生存中は 0）。
	Ammo                  uint16     // 残弾数（0〜MaxAmmo）。
	Reloading             bool       // リロード中なら true。
	ReloadRemainingMS     uint32     // リロード完了までの残り時間（ms）。
	CrouchStep            uint8      // サーバーが確定した屈伸の段階。
	Crouching, Sprinting  bool       // 確定した姿勢とダッシュ状態。
	Aiming                bool       // 照準中（ADS）なら true。
	Kills                 uint16     // キル数。
	Deaths                uint16     // デス数。
	Winner                bool       // 試合の勝者なら true。
	LastProcessedSequence uint32     // 最後に適用した入力の連番。
	VerticalVelocity      float32    // 垂直速度（m/s）。
	Grounded              bool       // 接地しているなら true。
}

// valid は位置の有限性と HP・生存状態・待ち時間の組合せを検査する。矛盾した状態をクライアントへ送らない。
func (player PlayerState) valid() bool {
	if player.ClientID == 0 {
		return false // ClientID 0 は無効。
	}
	if player.ObjectID == 0 {
		return false // ObjectID 0 は無効。
	}
	for _, value := range player.Position {
		if !finite(value) {
			return false // 位置に NaN・無限大が含まれている。
		}
	}
	for _, value := range []float32{player.Yaw, player.Pitch, player.VerticalVelocity} {
		if !finite(value) {
			return false // 角度・垂直速度に NaN・無限大が含まれている。
		}
	}
	if player.HP > 100 {
		return false // HP が上限を超えている。
	}
	if player.Ammo > 30 {
		return false // 残弾が装弾数を超えている。
	}
	// リロードしていないのに残り時間だけある状態では、UI と行動可否が食い違う。
	if !player.Reloading {
		if player.ReloadRemainingMS != 0 {
			return false // リロード中でないのにリロード残り時間がある。
		}
	}
	// 生存者は HP が必要で、復活待ち時間は持たない。
	if player.LifeState == 0 {
		if player.HP == 0 {
			return false // 生存中なのに HP 0。
		}
		return player.RespawnRemainingMS == 0
	}
	// 死亡者は HP 0 でなければならない。未定義の生存状態は下の false で拒否する。
	if player.LifeState == 1 {
		return player.HP == 0
	}
	return false // LifeState が未定義の値（0・1 以外）。
}

// appendFloat は float32 のビット列を big endian で書く。数値を整数へ丸めているわけではない。
func appendFloat(data []byte, value float32) []byte {
	return binary.BigEndian.AppendUint32(data, math.Float32bits(value))
}

// boolByte は C++ 側と同じ 0/1 の 1 byte 表現にそろえる。
func boolByte(value bool) byte {
	if value {
		return 1
	}
	return 0
}
