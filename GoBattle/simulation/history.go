// プレイヤー状態の履歴記録と参照を担当するファイル。

package simulation

import (
	"math"
	"sort"
)

// HistoryCapacity はプレイヤーごとに保持する過去サンプル数（ラグ補償用）。
const HistoryCapacity = 64

// Vec3 は (x, y, z) の3次元ベクトル（m）。
type Vec3 [3]float32

// finite は計算へ伝播すると比較や衝突判定を壊す NaN・無限大を除く。
func finite(value float32) bool {
	if math.IsNaN(float64(value)) {
		return false // NaN は比較・計算を壊す。
	}
	return !math.IsInf(float64(value), 0)
}

// validVector は3成分すべてが有限値（NaN・無限大でない）かを返す。
func validVector(value Vec3) bool {
	for _, component := range value {
		if !finite(component) {
			return false // NaN・無限大の成分がある。
		}
	}
	return true
}

// Sample はラグ補償用に記録する1Tick分のプレイヤー状態。
type Sample struct {
	Tick       uint32  // 記録したTick。
	Position   Vec3    // 位置。
	Yaw        float32 // 水平角（度）。
	SpawnEpoch uint32  // 復活するたびに増える番号。復活をまたいだサンプル同士を補間しない。
	CrouchStep float32 // 判定時点の姿勢。
	Alive      bool    // 生存していたなら true。
}

// C++ PlayerHistory と同じ最大 64 サンプル（連続記録なら両端は 63 Tick 差）。
// 更新と読取りはサーバー状態を所有する同一 goroutine で行う。
type History struct{ samples map[uint32][]Sample }

// Record はプレイヤーごとの固定 Tick 状態を古い順に保持する。呼出し側が同時アクセスを避ける。
func (history *History) Record(clientID uint32, sample Sample) {
	// 未割当て ID の状態を、実在するプレイヤーの履歴として登録しない。
	if clientID == 0 {
		return
	}
	// 不正な位置が残ると、その後の補間結果まで壊れるため記録しない。
	if !validVector(sample.Position) {
		return
	}
	// 回転も補間対象なので、有限でない値は位置が正常でも記録しない。
	if !finite(sample.Yaw) {
		return
	}
	// 最初の有効な記録を受け取った時点でプレイヤー別の履歴を作る。
	if history.samples == nil {
		history.samples = make(map[uint32][]Sample)
	}
	entries := history.samples[clientID]
	for index := range entries {
		// 同じ Tick の射撃前とルール適用後の記録は置き換え、履歴枠を二重に消費しない。
		if entries[index].Tick == sample.Tick {
			entries[index] = sample
			return
		}
	}
	if len(entries) > 0 {
		// 古い記録を末尾へ追加すると補間区間の順序が崩れる。Tick 差は符号付きで比較する。
		if int32(sample.Tick-entries[len(entries)-1].Tick) < 0 {
			return
		}
	}
	// 容量を固定し、直近の判定に不要な最古サンプルから捨てる。
	if len(entries) == HistoryCapacity {
		copy(entries, entries[1:])
		entries[len(entries)-1] = sample
	} else {
		entries = append(entries, sample)
	}
	history.samples[clientID] = entries
}

// Forget は退場者の履歴を破棄し、別接続へ過去の当たり判定を持ち越さない。
func (history *History) Forget(clientID uint32) { delete(history.samples, clientID) }

// Clear は試合の切替時に全員の履歴を破棄する。
func (history *History) Clear() { history.samples = nil }

// Count は指定プレイヤーの保持中のサンプル数を返す。
func (history *History) Count(clientID uint32) int { return len(history.samples[clientID]) }

// ClientIDs は map の走査順に依存させず、同距離の命中候補を毎回同じ順序で調べる。
func (history *History) ClientIDs() []uint32 {
	ids := make([]uint32, 0, len(history.samples))
	for id := range history.samples {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	return ids
}

// At は小数 Tick の位置を隣接サンプルから求める。履歴自体は変更しない。
// 範囲外は端の状態を返すため、許可する巻き戻し量は呼出し側で先に制限する。
func (history *History) At(clientID uint32, tick float64) (Sample, bool) {
	// 比較不能な時刻を端点への丸めで隠さず、参照失敗として返す。
	if math.IsNaN(tick) {
		return Sample{}, false
	}
	// 無限の時刻も有効な履歴参照ではない。
	if math.IsInf(tick, 0) {
		return Sample{}, false
	}
	entries := history.samples[clientID]
	// 未記録の相手を原点にいるものとして命中判定しない。
	if len(entries) == 0 {
		return Sample{}, false
	}
	first, last := entries[0], entries[len(entries)-1]
	if tick <= float64(first.Tick) {
		return first, true
	}
	if tick >= float64(last.Tick) {
		return last, true
	}
	for index := 0; index+1 < len(entries); index++ {
		first, second := entries[index], entries[index+1]
		// 小数 Tick を切り捨てると一つ前の区間を選び、補間せず端点へ丸めてしまう。
		if float64(first.Tick) > tick {
			continue
		}
		if float64(second.Tick) < tick {
			continue
		}
		// 同一時刻なら補間の分母が 0 になるため、記録値をそのまま使う。
		if first.Tick == second.Tick {
			return first, true
		}
		alpha := float32(math.Max(0, math.Min(1, (tick-float64(first.Tick))/float64(second.Tick-first.Tick))))
		if first.SpawnEpoch != second.SpawnEpoch {
			// 復活前後の位置を結んで存在しない相手を作らない。
			if alpha < .5 {
				return first, true
			}
			return second, true
		}
		result := first
		if alpha >= .5 {
			result.Tick = second.Tick
		}
		result.CrouchStep = first.CrouchStep + (second.CrouchStep-first.CrouchStep)*alpha
		for axis := range result.Position {
			result.Position[axis] = first.Position[axis] + (second.Position[axis]-first.Position[axis])*alpha
		}
		result.Yaw = first.Yaw + (second.Yaw-first.Yaw)*alpha
		// 死亡境界をまたぐ補間で、生存していない相手を命中対象へ戻さない。
		result.Alive = first.Alive && second.Alive
		return result, true
	}
	return last, true
}
