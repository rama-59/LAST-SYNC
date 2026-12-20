// ダメージと撃破通知のパケット生成を担当するファイル。

package protocol

import "encoding/binary"

// EncodeDamage は確定済みのダメージと位置を通知する。ここでは HP を変更しない。
func EncodeDamage(tick, attacker, victim uint32, point [3]float32, damage uint16) ([]byte, error) {
	if attacker == 0 {
		return nil, ErrPacket
	}
	if victim == 0 {
		return nil, ErrPacket
	}
	// 実ダメージのない通知で、クライアントの被弾表示だけを発生させない。
	if damage == 0 {
		return nil, ErrPacket
	}
	data := binary.BigEndian.AppendUint32(nil, tick)
	data = binary.BigEndian.AppendUint32(data, attacker)
	data = binary.BigEndian.AppendUint32(data, victim)
	for _, value := range point {
		if !finite(value) {
			return nil, ErrPacket
		}
		data = appendFloat(data, value)
	}
	return binary.BigEndian.AppendUint16(data, damage), nil
}

// EncodeKill は死亡の原因を既存形式へ変換する。killer=0 は環境要因として扱う。
func EncodeKill(tick, killer, victim uint32) ([]byte, error) {
	if victim == 0 {
		return nil, ErrPacket
	}
	// この通知形式では自分を倒したプレイヤーとして扱わない。誤ったキル表示を防ぐ。
	if killer == victim {
		return nil, ErrPacket
	}
	reason := byte(0)
	// プレイヤー ID のない環境死亡は理由 1。通常の他プレイヤーによる死亡は理由 0。
	if killer == 0 {
		reason = 1
	}
	data := binary.BigEndian.AppendUint32(nil, tick)
	data = binary.BigEndian.AppendUint32(data, killer)
	data = binary.BigEndian.AppendUint32(data, victim)
	return append(data, reason), nil
}
