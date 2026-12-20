// 接続先ごとの可視対象選択と優先順位付けを担当するファイル。

package server

import (
	"cmp"
	"math"
	"slices"

	"hkframework/battle/protocol"
)

// interestState は接続先ごとの可視範囲と、定義・差分基準を更新すべき時点を保持する。
type interestState struct {
	generations                         [protocol.MaxWireSlots]uint32 // スロットごとに最後に確認した世代。変わったら状態をリセットする。
	visible, advertised, absolute, ever [protocol.MaxWireSlots]bool   // visible: 今回選んだ可視対象、advertised: 定義で可視と通知済み、absolute: 次は完全状態で送る、ever: 一度でも可視になった。
	changed, age                        [protocol.MaxWireSlots]uint32 // changed: 可視状態が最後に変わったTick、age: 範囲内で未選択のまま待った累計Tick（優先度に加算）。
	lastInRange                         [protocol.MaxWireSlots]uint32 // 円形または扇形の条件を最後に満たした Tick。
	lastSelection                       uint32                        // 前回選択を行ったTick。
	order                               []byte                        // 今回選んだスロットの送信順（先頭は本人）。
	updateInterval                      [protocol.MaxWireSlots]uint32 // 更新周期。初回・再入場は absolute が優先。
	lastSent                            [protocol.MaxWireSlots]uint32 // 実際にページへ収録した tick。
}

// Tick deadlines are evaluated at the receiver's snapshot opportunities (normally 20 Hz).
func publicUpdateInterval(squared float64) uint32 {
	switch {
	case squared <= 30*30:
		return 0
	case squared <= 100*100:
		return protocol.TicksPerSecond / 10
	case squared <= 300*300:
		return protocol.TicksPerSecond / 5
	default:
		return protocol.TicksPerSecond / 2
	}
}

// interestCandidate は可視対象の候補と優先度。
type interestCandidate struct {
	slot     byte    // 候補のスロット番号。
	inRange  bool    // 範囲内なら true。範囲外で保持している候補より先に枠を割り当てる。
	priority float64 // 優先度（近いほど・待ちが長いほど高い）。
}

// contains は従来どおり三次元距離で半径を判定し、遠方の対象の向きだけを XZ 平面で比較する。
func (bounds interestBounds) contains(squared, horizontalSquared, forwardDot float64) bool {
	if squared <= bounds.nearSquared {
		return true
	}
	if squared > bounds.farSquared {
		return false
	}
	return horizontalSquared > 0 && forwardDot >= bounds.minCosine*math.Sqrt(horizontalSquared)
}

// selectGridInterest は近距離・前方扇形・範囲外保持の候補から、人数枠までの他プレイヤーを選ぶ。
func (server *Server) selectGridInterest(peer *session, grid *interestGrid) {
	state := &peer.quantized.interest
	now := server.tick - 1
	elapsed := now - state.lastSelection
	if state.order == nil {
		elapsed = 0
	}
	var candidates [protocol.MaxWireSlots]interestCandidate
	count := 0
	own := server.slotByClient[peer.id]
	observer := peer
	spectated := server.spectatorTarget(peer)
	if spectated != nil {
		observer = spectated
	}
	origin := observer.motion.Position
	// クライアントと同じく Yaw 0 度は +Z、+90 度は +X。観測者ごとに一度だけ求める。
	forwardX, forwardZ := math.Sincos(float64(observer.state.Yaw) * (math.Pi / 180))
	var slots [protocol.MaxWireSlots]byte
	for _, index := range grid.candidates(slots[:0], origin, float64(observer.state.Yaw), state.order) {
		retained := state.visible[index]
		generation := server.wireSlots[index].definition.Generation
		if state.generations[index] != generation {
			// 別世代の入場に退出閾値・範囲外保持・待機優先度を引き継がせない。
			server.resetDeltaSlot(peer, index)
			retained = false
			state.generations[index] = generation
			state.changed[index], state.age[index], state.lastInRange[index] = now, 0, 0
			state.absolute[index] = true
			peer.quantized.ready[index] = 0
		}
		if index == own {
			continue
		}
		target := grid.positions[index]
		dx := float64(target[0]) - float64(origin[0])
		dy := float64(target[1]) - float64(origin[1])
		dz := float64(target[2]) - float64(origin[2])
		horizontalSquared := dx*dx + dz*dz
		squared := dx*dx + dy*dy + dz*dz
		bounds := server.interest.enter
		if retained {
			bounds = server.interest.exit
		}
		inRange := bounds.contains(squared, horizontalSquared, dx*forwardX+dz*forwardZ)
		if inRange {
			if state.lastInRange[index] != state.lastSelection {
				state.age[index] = 0
			}
			state.lastInRange[index] = now
			// 長時間でも加算が wrap しない固定上限。優先度として十分な約18分分。
			state.age[index] = min(state.age[index]+min(elapsed, 65535), 65535)
		} else {
			state.age[index] = 0
			// 前回までの経過と今回分を広い型で足し、Tick の周回で期限が延びるのを防ぐ。
			outsideTicks := uint64(state.lastSelection-state.lastInRange[index]) + uint64(elapsed)
			if !retained || server.interest.lingerTicks == 0 || outsideTicks > uint64(server.interest.lingerTicks) {
				continue
			}
		}
		state.updateInterval[index] = publicUpdateInterval(squared)
		priority := protocol.AOIExitRadius - math.Sqrt(squared) + float64(state.age[index])*protocol.AOIAgePriorityPerTick
		if retained {
			if now-state.changed[index] < protocol.AOIMinResidenceTicks {
				priority += 1e9
			} else if peer.quantized.ready[index] != server.wireSlots[index].definition.Generation {
				// 定義受領待ちのまま入替えて、永久に一度も表示されない状態を防ぐ。
				priority += 1e9
			}
		}
		candidates[count] = interestCandidate{slot: index, inRange: inRange, priority: priority}
		count++
	}
	// 保持だけの対象は定義 ACK 待ちでも範囲内の対象に枠を譲る。同順位ではスロット順を維持する。
	// 型付き比較で候補配列をスタック上に保ち、観測者ごとの一時割り当てを避ける。
	slices.SortFunc(candidates[:count], func(a, b interestCandidate) int {
		// 観戦対象は密集時や他者の定義確認待ちでも先頭の他者枠を確保する。
		if spectated != nil {
			targetSlot := server.slotByClient[spectated.id]
			if (a.slot == targetSlot) != (b.slot == targetSlot) {
				if a.slot == targetSlot {
					return -1
				}
				return 1
			}
		}
		if a.inRange != b.inRange {
			if a.inRange {
				return -1
			}
			return 1
		}
		if a.priority == b.priority {
			return cmp.Compare(a.slot, b.slot)
		}
		return cmp.Compare(b.priority, a.priority)
	})
	selected := [protocol.MaxWireSlots]bool{}
	selected[own] = true
	state.order = append(state.order[:0], own)
	for _, candidate := range candidates[:min(count, server.interest.maxOthers)] {
		selected[candidate.slot] = true
		state.order = append(state.order, candidate.slot)
	}
	// 可視範囲が変わった対象は古い差分基準と定義確認を破棄する。
	for index, visible := range selected {
		if visible == state.visible[index] {
			continue
		}
		server.resetDeltaSlot(peer, byte(index))
		state.changed[index] = now
		state.absolute[index] = visible
		peer.quantized.ready[index] = 0
		if visible {
			state.ever[index] = true
		}
	}
	state.visible = selected
	state.lastSelection = now
}
