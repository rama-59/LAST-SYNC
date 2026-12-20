// 量子化された可視定義とスナップショットの送信を検証するテスト。

package server

import (
	"encoding/binary"
	"net"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

// 接続直後の旧定義を一度だけ補い、元のACKで通常配信を開始できることを確認する。
func TestCurrentAnchorUpgradeWhileWaitingForLegacyAck(t *testing.T) {
	battle := quantizedWorld(t)
	peer := battle.sessions[2]
	now := metricNow()
	if err := battle.queueDefinitions(peer, now); err != nil {
		t.Fatal(err)
	}
	slot := battle.slotByClient[3]
	state := peer.quantized
	original := state.pending[slot]
	before := peer.reliable.PendingCount()
	request := binary.BigEndian.AppendUint64([]byte{protocol.CurrentAnchorFormat}, state.delta.StreamID)
	battle.sessions[3].motion.Position[0] += 3
	if err := battle.buildPublicCache(battle.sortedPlayerIDs()); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 2; i++ {
		if err := battle.message(peer, nil, protocol.EntityDefinitions, request, now); err != nil {
			t.Fatal(err)
		}
		if err := battle.queueDefinitions(peer, now); err != nil {
			t.Fatal(err)
		}
		if state.pending[slot] != original || peer.reliable.PendingCount() != before+1 || state.ready[slot] != 0 {
			t.Fatal("upgrade restarted delivery or bypassed ACK")
		}
	}
	bundle, err := peer.reliable.Bundle()
	if err != nil {
		t.Fatal(err)
	}
	entries, err := protocol.DecodeReliable(bundle)
	if err != nil || len(entries) != before+1 {
		t.Fatal("missing upgrade", err)
	}
	payload := entries[before].Payload
	defs, err := protocol.DecodeSlotDefinitions(payload)
	if err != nil || payload[0] != protocol.CurrentAnchorFormat || len(defs) != 1 || defs[0].Slot != slot ||
		defs[0].EffectiveTick != state.interest.changed[slot] || defs[0].Anchor != battle.wireSlots[slot].cached {
		t.Fatal("wrong upgrade", defs, err)
	}
	peer.reliable.OnAck(original)
	if err := battle.queueDefinitions(peer, now); err != nil || state.ready[slot] != battle.wireSlots[slot].definition.Generation {
		t.Fatal("old ACK did not unlock ordinary updates", err)
	}
}

// 同じ相手を見直すたび、対応した接続だけがその時点の姿勢を定義から取得できる。
func TestCurrentAnchorOnInterestEntry(t *testing.T) {
	battle, ids := interestFixture(2)
	peer, target := battle.sessions[2], battle.sessions[3]
	if err := battle.ensureDeltaPeer(peer); err != nil {
		t.Fatal(err)
	}
	now := metricNow()
	stream := peer.quantized.delta.StreamID
	for _, data := range [][]byte{nil, {protocol.CurrentAnchorFormat},
		binary.BigEndian.AppendUint64([]byte{protocol.CurrentAnchorFormat}, stream^1),
		binary.BigEndian.AppendUint64([]byte{protocol.VisibilityDefinitionFormat}, stream)} {
		if err := battle.message(peer, nil, protocol.EntityDefinitions, data, now); err != nil || peer.quantized.currentAnchorEnabled {
			t.Fatal("invalid opt-in", err)
		}
	}
	request := binary.BigEndian.AppendUint64([]byte{protocol.CurrentAnchorFormat}, stream)
	if err := battle.message(peer, nil, protocol.EntityDefinitions, request, now); err != nil {
		t.Fatal(err)
	}
	if !peer.quantized.currentAnchorEnabled || target.quantized.currentAnchorEnabled {
		t.Fatal("opt-in must be per connection")
	}

	// 遠方の相手を振り向きで出し入れし、前回位置やスロット生成時の姿勢との混同を検出する。
	options := DefaultInterestOptions()
	options.LingerTicks = 0
	setTestInterest(t, battle, options)
	for i, yaw := range []float32{0, 180, 0} {
		peer.state.Yaw = yaw
		target.motion.Position = [3]float32{float32(i + 1), 2, 90}
		target.state.Yaw = float32(30 * (i + 1))
		battle.tick += 3
		if err := battle.buildPublicCache(ids); err != nil {
			t.Fatal(err)
		}
		battle.selectInterest(peer, ids)
		if err := battle.queueDefinitions(peer, now); err != nil {
			t.Fatal(err)
		}
		bundle, err := peer.reliable.Bundle()
		if err != nil {
			t.Fatal(err)
		}
		entries, err := protocol.DecodeReliable(bundle)
		if err != nil || len(entries) == 0 || entries[0].Type != protocol.EntityDefinitions || entries[0].Payload[0] != protocol.CurrentAnchorFormat {
			t.Fatal("missing current definitions", err)
		}
		defs, err := protocol.DecodeSlotDefinitions(entries[0].Payload)
		if err != nil || len(defs) == 0 {
			t.Fatal("empty definitions", err)
		}
		d := defs[len(defs)-1]
		if d.Slot != 1 || d.Active != (i != 1) || d.EffectiveTick != battle.tick-1 {
			t.Fatal("wrong visibility", d)
		}
		if d.Active && (d.Anchor != battle.wireSlots[1].cached || d.Anchor == battle.wireSlots[1].definition.Anchor) {
			t.Fatal("stale anchor or shared definition changed", d)
		}
		if peer.quantized.ready[1] != 0 || peer.quantized.delta.Baselines[1].Valid != 0 {
			t.Fatal("anchor unlocked a snapshot or created a baseline")
		}
		peer.reliable.OnAck(entries[len(entries)-1].Sequence)
	}
}

func TestQuantizedDefinitionWaitDoesNotBlockReadyShooter(t *testing.T) {
	battle, client, address := testServer(t)
	for id := uint32(2); id <= 3; id++ {
		peer := &session{id: id, spawnEpoch: 1, confirmed: true, state: protocol.PlayerState{ClientID: id, ObjectID: id + 10, HP: 100, Ammo: 30}, addresses: map[string]*net.UDPAddr{}}
		battle.players[id] = peer
		battle.sessions[id] = peer
	}
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	receiver := battle.sessions[2]
	receiver.addresses["test"] = address
	receiver.quantized = &quantizedPeer{}
	for _, id := range []uint32{2, 3} {
		receiver.quantized.interest.visible[battle.slotByClient[id]] = true
	}
	receiver.combatEvents = &combatEventQueue{}
	for id := uint32(2); id <= 3; id++ {
		index := battle.slotByClient[id]
		definition := battle.wireSlots[index].definition
		payload, err := protocol.EncodeQuantizedTrace(protocol.Trace{ShotID: id, ShooterID: id, Tick: 1, Endpoint: [3]float32{1, 0, 0}}, index, definition.Generation)
		if err != nil {
			t.Fatal(err)
		}
		receiver.combatEvents.push(protocol.CombatEvent{Type: protocol.QuantizedShotTrace, Payload: payload})
		if id == 3 {
			receiver.quantized.ready[index] = definition.Generation
		}
	}
	battle.tick = 3
	if err := battle.flushCombatEvents(); err != nil {
		t.Fatal(err)
	}
	packet := readPacket(t, client)
	_, events, err := protocol.DecodeCombatEvents(packet.Payload)
	if err != nil || len(events) != 1 {
		t.Fatal("ready event missing", err)
	}
	trace, err := protocol.DecodeQuantizedTrace(events[0].Payload)
	if err != nil || trace.ShotID != 3 {
		t.Fatal("wrong event selected")
	}
	if len(receiver.combatEvents.events) != 1 {
		t.Fatal("pending shooter was not retained")
	}
	index := battle.slotByClient[2]
	receiver.quantized.ready[index] = battle.wireSlots[index].definition.Generation
	battle.tick = 6
	if err := battle.flushCombatEvents(); err != nil {
		t.Fatal(err)
	}
	readPacket(t, client)
	if len(receiver.combatEvents.events) != 0 {
		t.Fatal("ready event not released")
	}
}

func quantizedWorld(t *testing.T) *Server {
	t.Helper()
	battle := combatWorld(t)
	if err := battle.SetCombatEventVersion(protocol.QuantizedProtocolVersion); err != nil {
		t.Fatal(err)
	}
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	for _, peer := range battle.sessions {
		if peer.quantized == nil {
			peer.quantized = &quantizedPeer{}
		}
		battle.selectInterest(peer, battle.sortedPlayerIDs())
	}
	return battle
}

func TestQuantizedDefinitionsAwaitReliableAck(t *testing.T) {
	battle := quantizedWorld(t)
	peer := battle.sessions[2]
	index := battle.slotByClient[2]
	now := metricNow()
	if err := battle.queueDefinitions(peer, now); err != nil {
		t.Fatal(err)
	}
	state := peer.quantized
	generation := battle.wireSlots[index].definition.Generation
	if state.sent[index] != generation || state.ready[index] != 0 {
		t.Fatal("queued definition prematurely marked ready")
	}
	payload, err := peer.reliable.Bundle()
	if err != nil {
		t.Fatal(err)
	}
	entries, err := protocol.DecodeReliable(payload)
	if err != nil {
		t.Fatal(err)
	}
	var definitionSequence uint16
	hasMetadata := false
	for _, entry := range entries {
		switch entry.Type {
		case protocol.EntityDefinitions:
			if entry.Payload[0] != protocol.VisibilityDefinitionFormat {
				t.Fatal("legacy receiver got current anchors without opting in")
			}
			if _, err := protocol.DecodeSlotDefinitions(entry.Payload); err != nil {
				t.Fatal(err)
			}
			definitionSequence = entry.Sequence
		case protocol.PlayerMetadata:
			if _, _, err := protocol.DecodePlayerMetadata(entry.Payload); err != nil {
				t.Fatal(err)
			}
			hasMetadata = true
		}
	}
	if definitionSequence == 0 || !hasMetadata {
		t.Fatal("join definitions or metadata not queued reliably")
	}
	// 入力処理済み連番を進めても、Reliable 定義の受領とは見なさない。
	peer.state.LastProcessedSequence = uint32(definitionSequence)
	if err := battle.queueDefinitions(peer, now.Add(time.Millisecond)); err != nil {
		t.Fatal(err)
	}
	if state.ready[index] != 0 {
		t.Fatal("processed input sequence was confused with definition ACK")
	}
	peer.reliable.OnAck(definitionSequence)
	if err := battle.queueDefinitions(peer, now.Add(2*time.Millisecond)); err != nil {
		t.Fatal(err)
	}
	if state.ready[index] != generation {
		t.Fatal("reliable definition ACK did not unlock delta")
	}
	if err := battle.buildPublicCache([]uint32{2, 3}); err != nil {
		t.Fatal(err)
	}
	slot := battle.wireSlots[index]
	if !slot.hasCache {
		t.Fatal("missing quantized cache")
	}

}

func TestQuantizedBaselineRequestResetsDefinitionsOnly(t *testing.T) {
	battle := quantizedWorld(t)
	peer := battle.sessions[2]
	index := battle.slotByClient[2]
	now := metricNow()
	if err := battle.queueDefinitions(peer, now); err != nil {
		t.Fatal(err)
	}
	state := peer.quantized
	sentGeneration := state.sent[index]
	address := &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: 12345}
	// 飛行中ページがある間の再要求は、Reliable backlog を増やさない。
	pending := peer.reliable.Pending()
	if err := battle.message(peer, address, protocol.SnapshotBaselineRequest, []byte{1}, now); err != nil {
		t.Fatal(err)
	}
	if state.sent[index] != sentGeneration || peer.reliable.Pending() != pending {
		t.Fatal("baseline request duplicated pending definitions")
	}
	peer.reliable.OnAck(state.pending[index])
	if err := battle.queueDefinitions(peer, now.Add(time.Second)); err != nil {
		t.Fatal(err)
	}
	peer.state.LastProcessedSequence = 1234
	pending = peer.reliable.Pending()
	if err := battle.message(peer, address, protocol.SnapshotBaselineRequest, []byte{1}, now.Add(2*time.Second)); err != nil {
		t.Fatal(err)
	}
	if state.sent[index] != 0 || state.ready[index] != 0 || state.hasMeta[index] {
		t.Fatal("baseline request did not invalidate sent definitions and metadata")
	}
	if peer.reliable.Pending() != pending || peer.state.LastProcessedSequence != 1234 {
		t.Fatal("baseline request modified reliable ACK state or processed input sequence")
	}
	if err := battle.queueDefinitions(peer, now.Add(3*time.Second)); err != nil {
		t.Fatal(err)
	}
	if state.sent[index] != sentGeneration || state.ready[index] != 0 {
		t.Fatal("baseline recovery did not requeue the same generation")
	}
}

func TestQuantizedSlotRemovalManagedRejoinAndTeleport(t *testing.T) {
	battle := quantizedWorld(t)
	peer := battle.sessions[2]
	peer.state.Kills = 9
	peer.state.HP = 42
	index := battle.slotByClient[2]
	original := battle.wireSlots[index].definition
	battle.managed = true
	battle.admission.started = true
	admitted := &member{id: "returning", clientID: 2, joined: true, connected: true}
	battle.admission.members = map[string]*member{"ticket": admitted}
	battle.remove(peer)
	if battle.players[2] != peer {
		t.Fatal("managed disconnect lost retained gameplay state")
	}
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	removed := battle.wireSlots[index].definition
	if removed.Active || removed.Generation <= original.Generation {
		t.Fatal("disconnected retained player remained a public ghost")
	}
	if retained, exists := battle.slotByClient[2]; !exists || retained != index {
		t.Fatal("managed reconnect lost reserved slot identity")
	}
	rejoined, err := battle.createSession(protocol.Join{Name: "returning"}, admitted, metricNow())
	if err != nil {
		t.Fatal(err)
	}
	if rejoined == nil {
		t.Fatal("managed same-ID rejoin rejected")
	}
	if rejoined.id != 2 || rejoined.state.HP != 42 || rejoined.state.Kills != 9 {
		t.Fatal("rejoin did not preserve authoritative identity/gameplay state")
	}
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	rejoinedIndex := battle.slotByClient[2]
	definition := battle.wireSlots[rejoinedIndex].definition
	if rejoinedIndex != index || !definition.Active || definition.Generation <= removed.Generation {
		t.Fatal("rejoin did not reuse slot with fresh generation")
	}
	if err := battle.buildPublicCache([]uint32{2, 3}); err != nil {
		t.Fatal(err)
	}
	rejoined.spawnEpoch++
	rejoined.motion.Position[0] += 100
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	teleported := battle.wireSlots[rejoinedIndex]
	if teleported.definition.Generation <= definition.Generation || teleported.hasCache {
		t.Fatal("teleport did not replace anchor and invalidate cached record")
	}
	if teleported.definition.Anchor.Position[0] != definition.Anchor.Position[0]+10000 {
		t.Fatal("teleport anchor did not move to the new position")
	}
}

func TestQuantizedPrestartRejoinBetweenTicksReplacesObject(t *testing.T) {
	battle := combatWorld(t)
	battle.started = false
	peer := battle.sessions[2]
	peer.spawnEpoch = 1
	if err := battle.SetCombatEventVersion(protocol.QuantizedProtocolVersion); err != nil {
		t.Fatal(err)
	}
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	index := battle.slotByClient[2]
	original := battle.wireSlots[index].definition
	battle.managed = true
	admitted := &member{id: "prestart", clientID: 2, joined: true, connected: true}
	battle.admission.members = map[string]*member{"ticket": admitted}
	battle.nextSpawn = 1

	// 受信処理中の切断→再入場を再現し、間でensureWireSlotsを呼ばない。
	battle.remove(peer)
	rejoined, err := battle.createSession(protocol.Join{Name: "prestart"}, admitted, metricNow())
	if err != nil {
		t.Fatal(err)
	}
	if rejoined == nil {
		t.Fatal("prestart rejoin rejected")
	}
	if rejoined.spawnEpoch != peer.spawnEpoch {
		t.Fatal("test must reproduce equal spawn epochs")
	}
	if rejoined.state.ObjectID == original.ObjectID {
		t.Fatal("test must create a new authoritative object")
	}
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	definition := battle.wireSlots[index].definition
	if definition.ObjectID != rejoined.state.ObjectID {
		t.Fatal("same-tick rejoin retained the previous ObjectID")
	}
	if definition.Generation <= original.Generation {
		t.Fatal("same-tick rejoin retained the previous generation")
	}
	want, err := protocol.QuantizePublic(battle.playerSnapshot(rejoined))
	if err != nil {
		t.Fatal(err)
	}
	if definition.Anchor != want {
		t.Fatal("same-tick rejoin retained the previous position anchor")
	}
}

func TestQuantizedStandaloneRemovalReleasesSlot(t *testing.T) {
	battle := quantizedWorld(t)
	index := battle.slotByClient[2]
	generation := battle.wireSlots[index].definition.Generation
	battle.remove(battle.sessions[2])
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	if _, exists := battle.slotByClient[2]; exists {
		t.Fatal("standalone removal retained active wire mapping")
	}
	definition := battle.wireSlots[index].definition
	if definition.Active || definition.ClientID != 0 || definition.Generation <= generation {
		t.Fatal("standalone removal failed to release identity with a new generation")
	}
}

func TestQuantizedCacheDirtyCheckUsesQuantizedValues(t *testing.T) {
	battle := quantizedWorld(t)
	ids := []uint32{2, 3}
	if err := battle.buildPublicCache(ids); err != nil {
		t.Fatal(err)
	}
	index := battle.slotByClient[2]
	slot := &battle.wireSlots[index]
	cached := slot.cached
	battle.sessions[2].motion.Position[0] += 0.001
	if err := battle.buildPublicCache(ids); err != nil {
		t.Fatal(err)
	}
	if slot.cached != cached {
		t.Fatal("sub-centimeter float change rebuilt identical public records")
	}
	battle.sessions[2].motion.Position[0] += 0.02
	if err := battle.buildPublicCache(ids); err != nil {
		t.Fatal(err)
	}
	if slot.cached == cached || slot.cached.Position[0] != 2 {
		t.Fatal("changed quantized coordinate did not refresh cached bytes")
	}
}
