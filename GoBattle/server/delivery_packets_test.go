// イベントとスナップショットのパケット配信を検証するテスト。

package server

import (
	"net"
	"testing"

	"hkframework/battle/protocol"
)

func TestBundledEventsFallbackAndFinalTick(t *testing.T) {
	battle, client, address := testServer(t)
	battle.delivery.Events = true
	battle.tick = 3
	peer := &session{id: 2, confirmed: true, quantized: &quantizedPeer{}, combatEvents: &combatEventQueue{}, addresses: map[string]*net.UDPAddr{"test": address}}
	battle.sessions[2] = peer
	battle.wireSlots[0].definition = protocol.SlotDefinition{Slot: 0, Generation: 1, Active: true}
	peer.quantized.ready[0] = 1
	peer.quantized.interest.visible[0] = true
	trace, err := protocol.EncodeQuantizedTrace(protocol.Trace{ShooterID: 2, ShotID: 1}, 0, 1)
	if err != nil {
		t.Fatal(err)
	}
	event := protocol.CombatEvent{Type: protocol.QuantizedShotTrace, Payload: trace}
	peer.combatEvents.push(event)
	records := make([][]byte, 100)
	for index := range records {
		records[index], err = protocol.EncodeDeltaPublicRecord(byte(index), 1, protocol.PublicState{Position: [3]int32{1 << 30, 1 << 30, 1 << 30}}, protocol.PublicState{}, 0, true, false)
		if err != nil {
			t.Fatal(err)
		}
	}
	snapshot, _, err := protocol.EncodeDeltaSnapshot(2, 1000, 1, 0, 1, 0, protocol.OwnState{Generation: 1}, records)
	if err != nil {
		t.Fatal(err)
	}
	if err = battle.sendSnapshotWithEvents(peer, snapshot); err != nil {
		t.Fatal(err)
	}
	if readPacket(t, client).Type != protocol.QuantizedSnapshot {
		t.Fatal("expected full snapshot")
	}
	if readPacket(t, client).Type != protocol.CombatEvents {
		t.Fatal("no room fallback lost trace")
	}
	if len(peer.combatEvents.events) != 0 {
		t.Fatal("sent fallback remained queued")
	}
	battle.ended = true
	battle.tick = 4
	battle.finalSent = true
	peer.combatEvents.push(event)
	if err = battle.flushCombatEvents(); err != nil {
		t.Fatal(err)
	}
	if readPacket(t, client).Type != protocol.CombatEvents {
		t.Fatal("final killing trace was stranded")
	}
}

func TestSplitPacketsRespectAOIAndRemainBounded(t *testing.T) {
	transport, client, address := testServer(t)
	battle, ids := interestFixture(100)
	battle.connection = transport.connection
	battle.delivery = DeliveryOptions{AOI: true, Delta: true, Split: true}
	// Definitions must be reliably acknowledged before any entity record is sent.
	for _, peer := range battle.sessions {
		battle.selectInterest(peer, ids)
		if err := battle.queueDefinitions(peer, metricNow()); err != nil {
			t.Fatal(err)
		}
		// 名前一覧を含む複数bundleの全Reliable通知を受領してから位置配信を検証する。
		for peer.reliable.PendingCount() > 0 {
			bundle, _ := peer.reliable.Bundle()
			entries, _ := protocol.DecodeReliable(bundle)
			for _, entry := range entries {
				peer.reliable.OnAck(entry.Sequence)
			}
		}
	}
	battle.sessions[2].addresses = map[string]*net.UDPAddr{"test": address}
	if err := battle.sendQuantizedSnapshots(ids, metricNow()); err != nil {
		t.Fatal(err)
	}
	snapshot := readDeltaPacket(t, client, battle.sessions[2])
	seen := [protocol.MaxWireSlots]bool{}
	if len(snapshot.Players) != 33 {
		t.Fatal("self plus AOI cap", len(snapshot.Players))
	}
	for _, record := range snapshot.Players {
		if seen[record.Slot] {
			t.Fatal("split duplicate")
		}
		seen[record.Slot] = true
	}
	if snapshot.Tick != battle.tick-1 || snapshot.Own.Generation == 0 {
		t.Fatal("missing tick/self")
	}
}

func TestFinalPagesWaitForReliableSpace(t *testing.T) {
	battle, ids := interestFixture(1)
	peer := battle.sessions[2]
	for index := 0; index < protocol.MaxReliableBacklog-1; index++ {
		if err := peer.reliable.Queue(protocol.Chat, []byte{1}); err != nil {
			t.Fatal(err)
		}
	}
	peer.quantized.finalPayloads = [][]byte{{1}, {2}, {3}}
	if err := battle.flushFinalSnapshots(ids, metricNow()); err != nil {
		t.Fatal(err)
	}
	if len(peer.quantized.finalPayloads) != 2 {
		t.Fatal("final tail was lost or duplicated")
	}
	if peer.deliveryFailed {
		t.Fatal("full queue disconnected client")
	}
	peer.reliable.OnAck(protocol.MaxReliableBacklog)
	if err := battle.flushFinalSnapshots(ids, metricNow()); err != nil {
		t.Fatal(err)
	}
	if len(peer.quantized.finalPayloads) != 0 {
		t.Fatal("final tail did not resume after ACK")
	}
	if peer.reliable.PendingCount() != 2 {
		t.Fatal("final prefix retransmitted as new messages")
	}
}
