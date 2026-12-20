// 接続先ごとの差分送信履歴、受信確認と基準管理を検証するテスト。

package server

import (
	"errors"
	"math"
	"testing"
	"time"
	"unsafe"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
)

func deltaFixture(t *testing.T) (*Server, *session, *snapshots.History, [protocol.MaxWireSlots]protocol.SlotDefinition) {
	t.Helper()
	battle := &Server{settings: DefaultSettings(), sessions: map[uint32]*session{}, epoch: 1}
	if err := battle.SetDeliveryOptions(DeliveryOptions{Delta: true, Split: true}); err != nil {
		t.Fatal(err)
	}
	peer := &session{id: 2}
	battle.sessions[2] = peer
	if err := battle.ensureDeltaPeer(peer); err != nil {
		t.Fatal(err)
	}
	var definitions [protocol.MaxWireSlots]protocol.SlotDefinition
	for slot := range definitions {
		definitions[slot] = protocol.SlotDefinition{Slot: byte(slot), Generation: 65536, Active: true, ClientID: uint32(slot + 2)}
		battle.wireSlots[slot].definition = definitions[slot]
		peer.quantized.interest.visible[slot] = true
		peer.quantized.interest.advertised[slot] = true
		battle.wireSlots[slot].cached = protocol.PublicState{Position: [3]int32{1000000 + int32(slot), -1000000, 1000000}, Alive: true}
	}
	return battle, peer, &snapshots.History{StreamID: peer.quantized.delta.StreamID}, definitions
}

// 実際の送信コードが使うrecord生成、ページ確定、ACK昇格を通し、復号値を送信時の正本と比較する。
func TestDeltaLossReorderDuplicateAndPartialPages(t *testing.T) {
	battle, peer, receiver, definitions := deltaFixture(t)
	state := peer.quantized.delta
	splitSeen := false
	for step := uint32(0); step < 160; step++ {
		tick := uint32(math.MaxUint32-150) + step*3
		battle.tick = tick + 1
		frame := state.Put(tick, battle.epoch, snapshotNowNS())
		if frame == nil {
			t.Fatal("history rejected tick", tick)
		}
		var records [][]byte
		var reasons []string
		for slot := range definitions {
			wire := &battle.wireSlots[slot]
			wire.cached.Position[0] += int32(step % 3)
			wire.cached.Yaw = uint16(step % 256)
			if step == 159 {
				state.Baselines[slot] = snapshotReference{}
			}
			record, reason, err := battle.deltaRecord(peer, byte(slot), tick, frame.AtNS)
			if err != nil {
				t.Fatal(err)
			}
			records, reasons = append(records, record), append(reasons, reason)
		}
		var pages [][]byte
		first := 0
		for len(records) > 0 {
			page := byte(len(pages))
			payload, count, err := protocol.EncodeDeltaSnapshot(tick, 0, 1, battle.epoch, state.StreamID, page, protocol.OwnState{Generation: 1}, records)
			if err != nil {
				t.Fatal(err)
			}
			for i := 0; i < count; i++ {
				slot := first + i
				flags, reason := deltaEntryMetrics(records[i], reasons[i])
				frame.Entries[slot] = snapshots.Entry{State: battle.wireSlots[slot].cached, Generation: definitions[slot].Generation, Page: page, Flags: flags, Bytes: byte(len(records[i])), Reason: reason}
			}
			frame.PageCount = page + 1
			packet, err := protocol.EncodePacket(protocol.Packet{Type: protocol.QuantizedSnapshot, Payload: payload})
			if err != nil {
				t.Fatal(err)
			}
			if len(packet) > 1200 {
				t.Fatal("MTU", len(packet))
			}
			outbound := outboundDatagram{id: peer.id, kind: protocol.QuantizedSnapshot, data: packet}
			// OS送信失敗・短い書込みはACK可能な履歴を作らない。
			battle.snapshotWritten(outbound, 0, errors.New("injected send failure"))
			battle.snapshotWritten(outbound, len(packet)-1, nil)
			if frame.SentMask&(1<<page) != 0 {
				t.Fatal("failed write committed")
			}
			battle.snapshotWritten(outbound, len(packet), nil)
			pages = append(pages, payload)
			first += count
			records, reasons = records[count:], reasons[count:]
		}
		if len(pages) > 1 {
			splitSeen = true
		}
		for page := len(pages) - 1; page >= 0; page-- {
			if step < 159 {
				if (int(step)+page)%7 == 0 {
					continue
				}
			}
			decoded, err := protocol.DecodeDeltaSnapshot(pages[page])
			if err != nil {
				t.Fatal(err)
			}
			for duplicate := 0; duplicate < 2; duplicate++ {
				restored, err := receiver.Restore(decoded, &definitions, frame.AtNS)
				if err != nil {
					t.Fatal("valid retained ACK baseline unavailable", step, page, err)
				}
				for _, record := range decoded.Players {
					if restored.Entries[record.Slot].State != frame.Entries[record.Slot].State {
						t.Fatal("oracle mismatch", step, record.Slot)
					}
				}
			}
		}
		ack := protocol.SnapshotAck{StreamID: state.StreamID, Receipts: receiver.Receipts()}
		if step%5 != 0 {
			battle.acknowledgeSnapshots(peer, ack)
		}
		if state.Count > 32 {
			t.Fatal("history grew")
		}
	}
	if !splitSeen {
		t.Fatal("split untested")
	}
	for slot := range definitions {
		got, found := receiver.Lookup(battle.tick-1, byte(slot), definitions[slot].Generation, 0)
		if !found {
			t.Fatal("final repair absent", slot)
		}
		if got != battle.wireSlots[slot].cached {
			t.Fatal("repair mismatch", slot)
		}
	}
}

func TestDeltaAckGuardsFallbackAndMemory(t *testing.T) {
	battle, peer, _, _ := deltaFixture(t)
	state := peer.quantized.delta
	if unsafe.Sizeof(*state) != 136224 {
		t.Fatal("memory contract", unsafe.Sizeof(*state))
	}
	battle.tick = 104
	frame := state.Put(100, battle.epoch, snapshotNowNS())
	frame.Entries[0] = snapshots.Entry{State: battle.wireSlots[0].cached, Generation: 65536, Page: 0, Flags: 1}
	frame.Entries[1] = snapshots.Entry{State: battle.wireSlots[1].cached, Generation: 65536, Page: 1, Flags: 1}
	frame.SentMask = 1
	ack := func(stream uint64, tick uint32, page byte) {
		battle.acknowledgeSnapshots(peer, protocol.SnapshotAck{StreamID: stream, Receipts: []protocol.SnapshotReceipt{{Tick: tick, Page: page}}})
	}
	ack(state.StreamID+1, 100, 0)
	ack(state.StreamID, 104, 0)
	ack(state.StreamID, 100, 1)
	if state.Baselines[0].Valid != 0 {
		t.Fatal("invalid ACK accepted")
	}
	ack(state.StreamID, 100, 0)
	ack(state.StreamID, 100, 0)
	if state.Baselines[0].Tick != 100 {
		t.Fatal("ACK not promoted")
	}
	if state.Baselines[1].Valid != 0 {
		t.Fatal("partial page ACK promoted other page")
	}
	state.Full[0] = snapshotFullClock{Tick: 100, AtNS: frame.AtNS, Valid: 1}
	check := func(want string) {
		t.Helper()
		record, reason, err := battle.deltaRecord(peer, 0, battle.tick-1, snapshotNowNS())
		if err != nil {
			t.Fatal(err)
		}
		if reason != want {
			t.Fatal("reason", reason, want)
		}
		if want != "" {
			if record[0]&128 == 0 {
				t.Fatal("fallback not Full")
			}
		}
	}
	check("")
	state.Full[0].AtNS -= int64(time.Second)
	check("periodic")
	frame.AtNS -= int64(2 * time.Second)
	check("expired")
	state.Baselines[0] = snapshotReference{}
	check("missing")
	battle.ended = true
	check("final")
	battle.ended = false
	battle.delivery.AOI = true
	peer.quantized.interest.changed[0] = 103
	peer.quantized.interest.absolute[0] = true
	check("scope")
	peer.quantized.delta = nil
	if err := battle.ensureDeltaPeer(peer); err != nil {
		t.Fatal(err)
	}
	if peer.quantized.delta.StreamID == state.StreamID {
		t.Fatal("reconnection reused stream")
	}
}

func TestLatestProtocolAndMandatoryDelta(t *testing.T) {
	battle := combatWorld(t)
	if !battle.delivery.Delta || !battle.delivery.AOI {
		t.Fatal("latest defaults missing")
	}
	for _, version := range []uint16{26, 27, 28, 29, protocol.ProtocolVersion} {
		err := battle.SetCombatEventVersion(version)
		if (err == nil) != (version == protocol.ProtocolVersion) {
			t.Fatal("version guard", version, err)
		}
	}
	if err := battle.SetDeliveryOptions(DeliveryOptions{}); err != nil {
		t.Fatal(err)
	}
	if !battle.delivery.Delta || !battle.delivery.AOI {
		t.Fatal("mandatory delivery disabled")
	}
}

func TestDeltaFinalReliableAndDisconnect(t *testing.T) {
	battle := quantizedWorld(t)
	battle.delivery = DeliveryOptions{Delta: true, Split: true}
	ids := []uint32{2, 3}
	for _, id := range ids {
		peer := battle.sessions[id]
		if err := battle.ensureDeltaPeer(peer); err != nil {
			t.Fatal(err)
		}
		for _, other := range ids {
			slot := battle.slotByClient[other]
			generation := battle.wireSlots[slot].definition.Generation
			peer.quantized.ready[slot], peer.quantized.sent[slot] = generation, generation
		}
	}
	battle.tick = 10
	battle.ended = true
	if err := battle.sendQuantizedSnapshots(ids, metricNow()); err != nil {
		t.Fatal(err)
	}
	peer := battle.sessions[2]
	bundle, err := peer.reliable.Bundle()
	if err != nil {
		t.Fatal(err)
	}
	entries, err := protocol.DecodeReliable(bundle)
	if err != nil {
		t.Fatal(err)
	}
	found := false
	for _, entry := range entries {
		if entry.Type != protocol.QuantizedSnapshot {
			continue
		}
		found = true
		snapshot, err := protocol.DecodeDeltaSnapshot(entry.Payload)
		if err != nil {
			t.Fatal(err)
		}
		for _, record := range snapshot.Players {
			if !record.Absolute {
				t.Fatal("final used delta")
			}
		}
		if len(entry.Payload)+11 > 1200 {
			t.Fatal("final MTU")
		}
	}
	if !found {
		t.Fatal("final not queued reliably")
	}
	if peer.quantized.delta.Find(9).SentMask != 0 {
		t.Fatal("Reliable final became Snapshot ACK basis")
	}
	battle.remove(peer)
	if peer.quantized.delta != nil {
		t.Fatal("disconnected history retained")
	}
	if battle.sessions[2] != nil {
		t.Fatal("disconnected session retained")
	}
}
