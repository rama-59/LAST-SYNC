// 戦闘イベントの配信先選択と送信を担当するファイル。

package server

import (
	"fmt"
	"hkframework/battle/protocol"
)

// combatEventQueue は接続ごとの送信待ち戦闘イベント（上限 MaxQueuedCombatEvents）。
type combatEventQueue struct {
	events []protocol.CombatEvent // 本文は生成側から共有する不変データ。切断と送信時に参照を外す。
}

// push はキューを有限に保ち、上限到達時は最も古い未送信イベントを落とす。
func (queue *combatEventQueue) push(event protocol.CombatEvent) bool {
	dropped := false
	if len(queue.events) == protocol.MaxQueuedCombatEvents {
		copy(queue.events, queue.events[1:])
		queue.events = queue.events[:len(queue.events)-1]
		dropped = true
	}
	queue.events = append(queue.events, event)
	return dropped
}

// SetCombatEventVersion は現行版だけを受け付け、古い通信形式への切り替えを拒否する。
func (server *Server) SetCombatEventVersion(version uint16) error {
	if server.connection != nil {
		return fmt.Errorf("select event version before Run")
	}
	switch version {
	case protocol.ProtocolVersion:
		return nil
	}
	return fmt.Errorf("unsupported combat event protocol version")
}

// protocolVersion はサーバーが話すプロトコルバージョンを返す。
func (server *Server) protocolVersion() uint16 { return protocol.ProtocolVersion }

// recordRecipients は弾道またはダメージイベントの送信先数を計測値に加える。
func (server *Server) recordRecipients(damage bool, count int) {
	if server.metrics == nil {
		return
	}
	if !server.metrics.active(metricNow()) {
		return
	}
	if damage {
		server.metrics.damageEvents++
		server.metrics.damageTargets += uint64(count)
	} else {
		server.metrics.traceEvents++
		server.metrics.traceTargets += uint64(count)
	}
}

// withinCombatRadius は2点の距離が戦闘イベントの配信半径以内かを返す。
func withinCombatRadius(a, b [3]float32) bool {
	var squared float64
	for i := 0; i < 3; i++ {
		delta := float64(a[i]) - float64(b[i])
		squared += delta * delta
	}
	return squared <= protocol.CombatEventRadius*protocol.CombatEventRadius
}

// sendTraceEvent は弾道イベントを、射撃者・被弾者と配信半径内のプレイヤーの送信キューへ積む。
func (server *Server) sendTraceEvent(shooter *session, victimID uint32, kind protocol.PacketType, payload []byte) error {

	victim := server.players[victimID]
	recipients := 0
	for _, peer := range server.sessions {

		// 自分は最初の送信位相より前でも可視。Traceは定義ACKまでキューで待つ。
		if peer.id != shooter.id {
			if peer.quantized == nil {
				continue
			}
			if !peer.quantized.interest.visible[server.slotByClient[shooter.id]] {
				continue
			}
		}

		selected := server.delivery.AOI
		if peer.id == shooter.id {
			selected = true
		}
		if peer.id == victimID {
			selected = true
		}
		if !selected {
			selected = withinCombatRadius(peer.motion.Position, shooter.motion.Position)
		}
		if !selected {
			if victim != nil {
				selected = withinCombatRadius(peer.motion.Position, victim.motion.Position)
			}
		}
		if !selected {
			continue
		}
		recipients++
		if peer.combatEvents == nil {
			peer.combatEvents = &combatEventQueue{}
		}
		if peer.combatEvents.push(protocol.CombatEvent{Type: kind, Payload: payload}) {
			if server.metrics != nil {
				server.metrics.queueDropped++
				server.metrics.queueOverflow++
			}
		}
		if server.metrics != nil {
			if len(peer.combatEvents.events) > server.metrics.queuePeak {
				server.metrics.queuePeak = len(peer.combatEvents.events)
			}
		}
	}
	server.recordRecipients(false, recipients)
	return nil
}

// sendDamage はダメージイベントを攻撃者と被弾者にだけ即座に送る。
func (server *Server) sendDamage(attacker, target *session, payload []byte) error {

	// 配信先は必ず当事者だけなので、Damageは全件が即送の例外に該当する。
	recipients := 0
	for index, id := range []uint32{attacker.id, target.id} {
		if index == 1 {
			if id == attacker.id {
				continue
			}
		}
		peer := server.sessions[id]
		if peer == nil {
			continue
		}
		recipients++
		if err := server.send(peer, protocol.DamageApplied, payload); err != nil {
			return err
		}
	}
	server.recordRecipients(true, recipients)
	return nil
}

// readyCombatEvents はキュー順を保ち、未確認の射手が別の射手の配信を止めないよう選別する。
func (server *Server) readyCombatEvents(peer *session) ([]protocol.CombatEvent, []int, error) {
	queue := peer.combatEvents
	if queue == nil {
		return nil, nil, nil
	}

	if peer.quantized == nil {
		return nil, nil, nil
	}
	ready := make([]protocol.CombatEvent, 0, len(queue.events))
	indexes := make([]int, 0, len(queue.events))
	retained := queue.events[:0]
	for _, event := range queue.events {
		isReady := true
		if event.Type == protocol.QuantizedShotTrace {
			trace, err := protocol.DecodeQuantizedTrace(event.Payload)
			if err != nil {
				return nil, nil, err
			}
			definition := server.wireSlots[trace.Slot].definition
			stale := !definition.Active

			if !peer.quantized.interest.visible[trace.Slot] {
				stale = true
			}

			if definition.Generation != trace.Generation {
				stale = true
			}
			if stale {
				if server.metrics != nil {
					server.metrics.queueDropped++
				}
				continue
			}
			isReady = peer.quantized.ready[trace.Slot] == trace.Generation
		}
		if isReady {
			ready = append(ready, event)
			indexes = append(indexes, len(retained))
		}
		retained = append(retained, event)
	}
	clear(queue.events[len(retained):])
	queue.events = retained
	return ready, indexes, nil
}

// consumeCombatEvents は送信対象に選ばれた分だけ除去し、定義待ちのイベントを残す。
func consumeCombatEvents(queue *combatEventQueue, indexes []int, count int) {
	if indexes == nil {
		copy(queue.events, queue.events[count:])
		remaining := len(queue.events) - count
		clear(queue.events[remaining:])
		queue.events = queue.events[:remaining]
		return
	}
	next := 0
	retained := queue.events[:0]
	for index, event := range queue.events {
		if next < count {
			if index == indexes[next] {
				next++
				continue
			}
		}
		retained = append(retained, event)
	}
	clear(queue.events[len(retained):])
	queue.events = retained
}

// sendSnapshotWithEvents は空き容量にイベントを同梱し、残りを別送してからキューを更新する。
func (server *Server) sendSnapshotWithEvents(peer *session, snapshot []byte) error {
	if !peer.confirmed {
		return server.send(peer, protocol.QuantizedSnapshot, snapshot)
	}
	events, indexes, err := server.readyCombatEvents(peer)
	if err != nil {
		return err
	}
	if len(events) == 0 {
		return server.send(peer, protocol.QuantizedSnapshot, snapshot)
	}
	encodeBundle := protocol.EncodeDeltaSnapshotEvents

	payload, count, err := encodeBundle(snapshot, server.tick-1, events)
	if err != nil {
		return err
	}
	if count == 0 {
		err = server.send(peer, protocol.QuantizedSnapshot, snapshot)
	} else {
		err = server.send(peer, protocol.SnapshotEvents, payload)
	}
	if err != nil {
		return err
	}
	if count < len(events) {
		// 同梱余地が少ない状態が続いてもTraceを飢餓にしない。残りは一束だけ別送する。
		remaining, extra, encodeErr := protocol.EncodeCombatEvents(server.tick-1, events[count:])
		if encodeErr != nil {
			return encodeErr
		}
		if err = server.send(peer, protocol.CombatEvents, remaining); err != nil {
			return err
		}
		count += extra
		if server.metrics != nil {
			if server.metrics.active(metricNow()) {
				server.metrics.eventBundleFallbacks++
			}
		}
	}
	consumeCombatEvents(peer.combatEvents, indexes, count)
	return nil
}

// flushCombatEvents は送信キューの戦闘イベントを、配信周期に合わせて各接続へ送り出す。
func (server *Server) flushCombatEvents() error {

	if server.delivery.Events {
		if !server.ended {
			return nil
		}
	}
	if !server.delivery.Events {
		if !server.delivery.Stagger {
			if server.tick%protocol.CombatEventIntervalTicks != 0 {
				return nil
			}
		}
	}
	server.metricStage("combat_event_send")
	for _, peer := range server.sessions {
		if !server.peerPhaseDue(peer) {
			continue
		}
		// 接続先が一つに確定してから束を送る。
		if !peer.confirmed {
			continue
		}
		events, indexes, err := server.readyCombatEvents(peer)
		if err != nil {
			return err
		}
		if len(events) == 0 {
			continue
		}
		payload, count, err := protocol.EncodeCombatEvents(server.tick-1, events)
		if err != nil {
			return err
		}
		if err = server.send(peer, protocol.CombatEvents, payload); err != nil {
			return err
		}
		// 非信頼イベントは一回の送信試行後に外す。残りは次回へ持ち越す。
		consumeCombatEvents(peer.combatEvents, indexes, count)
	}
	return nil
}
