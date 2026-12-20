// 参加者名の割り当てを担当するファイル。

package server

import "strconv"

// 同名は C++ と同じ「名前 1」の形にする。全同名参加者の退出時に連番を戻す。
func (server *Server) assignName(requested string) (string, bool) {
	ordinal := server.nameOrdinals[requested]
	for {
		name := requested
		if ordinal != 0 {
			name += " " + strconv.FormatUint(uint64(ordinal), 10)
		}
		used := false
		for _, peer := range server.sessions {
			if peer.name == name {
				used = true
				break
			}
		}
		if !used {
			if ordinal == ^uint32(0) {
				server.nameOrdinals[requested] = ordinal
			} else {
				server.nameOrdinals[requested] = ordinal + 1
			}
			return name, true
		}
		// 最大番号でも名前が衝突した。0 へ巻き戻して無限探索する代わりに入場側へ失敗を返す。
		if ordinal == ^uint32(0) {
			return "", false
		}
		ordinal++
	}
}
