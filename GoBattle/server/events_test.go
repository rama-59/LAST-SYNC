// 戦闘イベントの配信先選択と送信を検証するテスト。

package server

import (
	"encoding/binary"
	"hkframework/battle/protocol"
	"net"
	"os"
	"testing"
	"time"
)

func noCombatPacket(t *testing.T, connection *net.UDPConn) {
	t.Helper()
	connection.SetReadDeadline(time.Now().Add(10 * time.Millisecond))
	var buffer [1500]byte
	if _, _, err := connection.ReadFromUDP(buffer[:]); err == nil {
		t.Fatal("unexpected event packet")
	}
}
func TestCombatRecipientsImmediateDamageAndCarry(t *testing.T) {
	battle, _, _ := testServer(t)
	clients := map[uint32]*net.UDPConn{}
	for id := uint32(2); id < 6; id++ {
		client, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { client.Close() })
		clients[id] = client
		peer := &session{id: id, confirmed: true, quantized: &quantizedPeer{}, addresses: map[string]*net.UDPAddr{"test": client.LocalAddr().(*net.UDPAddr)}}
		peer.quantized.interest.visible[0] = id < 5
		peer.quantized.ready[0] = 1
		battle.sessions[id] = peer
		battle.players[id] = peer
	}
	battle.slotByClient = map[uint32]byte{2: 0}
	battle.wireSlots[0].definition = protocol.SlotDefinition{Generation: 1, Active: true}
	trace, err := protocol.EncodeQuantizedTrace(protocol.Trace{ShotID: 1, ShooterID: 2, Endpoint: [3]float32{10, 0, 0}, Kind: 2}, 0, 1)
	if err != nil {
		t.Fatal(err)
	}
	if err = battle.sendTraceEvent(battle.players[2], 3, protocol.QuantizedShotTrace, trace); err != nil {
		t.Fatal(err)
	}
	for _, id := range []uint32{2, 3, 4} {
		if battle.sessions[id].combatEvents == nil {
			t.Fatal("visible recipient omitted", id)
		}
		noCombatPacket(t, clients[id])
	}
	if battle.sessions[5].combatEvents != nil {
		t.Fatal("outside AOI recipient included")
	}
	damage, _ := protocol.EncodeDamage(1, 2, 3, [3]float32{10, 0, 0}, 10)
	if err = battle.sendDamage(battle.players[2], battle.players[3], damage); err != nil {
		t.Fatal(err)
	}
	for _, id := range []uint32{2, 3} {
		if readPacket(t, clients[id]).Type != protocol.DamageApplied {
			t.Fatal("damage not immediate")
		}
	}
	noCombatPacket(t, clients[4])
	battle.tick = 1
	if err = battle.flushCombatEvents(); err != nil {
		t.Fatal(err)
	}
	noCombatPacket(t, clients[2])
	battle.tick = 3
	if err = battle.flushCombatEvents(); err != nil {
		t.Fatal(err)
	}
	for _, id := range []uint32{2, 3, 4} {
		p := readPacket(t, clients[id])
		_, events, err := protocol.DecodeCombatEvents(p.Payload)
		if p.Type != protocol.CombatEvents || err != nil || len(events) != 1 {
			t.Fatal("batch missing", err)
		}
	}
	queue := battle.sessions[2].combatEvents
	for i := 0; i < 100; i++ {
		queue.push(protocol.CombatEvent{Type: protocol.QuantizedShotTrace, Payload: trace})
	}
	before := len(queue.events)
	battle.tick = 6
	if err = battle.flushCombatEvents(); err != nil {
		t.Fatal(err)
	}
	readPacket(t, clients[2])
	if len(queue.events) == 0 || len(queue.events) >= before {
		t.Fatal("overflow not carried")
	}
	for i := 0; i < 200; i++ {
		queue.push(protocol.CombatEvent{Type: protocol.QuantizedShotTrace, Payload: []byte{byte(i)}})
	}
	if len(queue.events) != protocol.MaxQueuedCombatEvents || queue.events[0].Payload[0] != 72 {
		t.Fatal("oldest not dropped")
	}
}
func TestCombatVersionRejectsLegacyHandshake(t *testing.T) {
	battle, client, address := testServer(t)
	join, err := os.ReadFile("../protocol/testdata/join.bin")
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now()
	for _, version := range []uint16{26, 27, 28, 29, 30} {
		binary.BigEndian.PutUint16(join, version)
		if err = battle.handshake(address, join, now); err != nil {
			t.Fatal(err)
		}
		reject := readPacket(t, client)
		if reject.Type != protocol.Reject || binary.BigEndian.Uint16(reject.Payload[1:]) != protocol.ProtocolVersion || len(battle.sessions) != 0 {
			t.Fatal("old version accepted")
		}
		now = now.Add(time.Second)
	}
	binary.BigEndian.PutUint16(join, protocol.ProtocolVersion)
	if err = battle.handshake(address, join, now); err != nil {
		t.Fatal(err)
	}
	if readPacket(t, client).Type != protocol.HandshakeAck {
		t.Fatal("current version rejected")
	}
}
