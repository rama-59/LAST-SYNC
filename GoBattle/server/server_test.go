// UDP サーバーの初期化、受信ループと接続処理を検証するテスト。

package server

import (
	"encoding/binary"
	"net"
	"os"
	"testing"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

func testServer(t *testing.T) (*Server, *net.UDPConn, *net.UDPAddr) {
	t.Helper()
	world, err := simulation.LoadMap("../../Data/Maps/Default.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	battle, err := New(world, simulation.DefaultBody(), 20, 0, DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	connection, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { connection.Close() })
	battle.connection = connection
	client, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { client.Close() })
	return battle, client, client.LocalAddr().(*net.UDPAddr)
}

func readPacket(t *testing.T, connection *net.UDPConn) protocol.Packet {
	t.Helper()
	connection.SetReadDeadline(time.Now().Add(time.Second))
	buffer := make([]byte, 1500)
	size, _, err := connection.ReadFromUDP(buffer)
	if err != nil {
		t.Fatal(err)
	}
	packet, err := protocol.DecodePacket(buffer[:size])
	if err != nil {
		t.Fatal(err)
	}
	return packet
}

func TestHandshakeRetrySnapshotCadenceAndTimeout(t *testing.T) {
	battle, client, address := testServer(t)
	join, err := os.ReadFile("../protocol/testdata/join.bin")
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now()
	if err = battle.handshake(address, join, now); err != nil {
		t.Fatal(err)
	}
	ack := readPacket(t, client)
	if ack.Type != protocol.HandshakeAck {
		t.Fatal("join ack missing")
	}
	settings := readPacket(t, client)
	if settings.Type != protocol.Reliable {
		t.Fatal("settings must be reliable")
	}
	if err = battle.handshake(address, join, now); err != nil {
		t.Fatal(err)
	}
	secondAck := readPacket(t, client)
	readPacket(t, client)
	if string(ack.Payload) != string(secondAck.Payload) {
		t.Fatal("retry created different session")
	}
	if len(battle.sessions) != 1 {
		t.Fatal("retry duplicated player")
	}
	peer := battle.sessions[2]
	peer.reliable.OnAck(1)
	for tick := 0; tick < 60; tick++ {
		if err = battle.fixedUpdate(now.Add(time.Duration(tick) * tickInterval)); err != nil {
			t.Fatal(err)
		}
		if (tick+1)%3 == 0 {
			snapshot := readDeltaPacket(t, client, peer)
			if snapshot.Tick != uint32(tick) {
				t.Fatal("snapshot tick differs from pre-increment state")
			}
			if snapshot.Own.Generation == 0 {
				t.Fatal("missing self state")
			}
		}
	}
	client.SetReadDeadline(time.Now().Add(20 * time.Millisecond))
	if _, _, err = client.ReadFromUDP(make([]byte, 1500)); err == nil {
		t.Fatal("extra snapshot beyond 20Hz")
	}
	if err = battle.fixedUpdate(now.Add(connectionTimeout)); err != nil {
		t.Fatal(err)
	}
	if len(battle.sessions) != 0 {
		t.Fatal("expired session retained")
	}
	if len(battle.endpoints) != 0 {
		t.Fatal("expired endpoint retained")
	}
}

func TestInputSessionAndEpochValidation(t *testing.T) {
	battle, _, address := testServer(t)
	now := time.Now()
	peer := &session{id: 2, addresses: map[string]*net.UDPAddr{address.String(): address}}
	battle.sessions[2] = peer
	battle.endpoints[address.String()] = 2
	data, err := os.ReadFile("../protocol/testdata/input-batch.bin")
	if err != nil {
		t.Fatal(err)
	}
	commands, err := protocol.DecodeCommands(data, 2)
	if err != nil {
		t.Fatal(err)
	}
	if err := battle.ensureDeltaPeer(peer); err != nil {
		t.Fatal(err)
	}
	data, err = protocol.AppendSnapshotAck(data, protocol.SnapshotAck{StreamID: peer.quantized.delta.StreamID})
	if err != nil {
		t.Fatal(err)
	}
	battle.epoch = commands[0].InputEpoch + 1
	battle.message(peer, address, protocol.PlayerCommand, data, now)
	if peer.pending.hasCommand {
		t.Fatal("stale epoch accepted")
	}
	battle.epoch = commands[0].InputEpoch
	battle.message(peer, address, protocol.PlayerCommand, data, now)
	if !peer.pending.hasCommand {
		t.Fatal("valid input discarded")
	}
	last := peer.lastReceivedSequence
	peer.pending = pendingInput{}
	battle.message(peer, address, protocol.PlayerCommand, data, now)
	if peer.pending.hasCommand {
		t.Fatal("duplicate sequence replayed")
	}
	binary.BigEndian.PutUint32(data[1:5], 3)
	battle.message(peer, address, protocol.PlayerCommand, data, now)
	if peer.lastReceivedSequence != last {
		t.Fatal("spoofed client affected queue")
	}
	if peer.pending.hasCommand {
		t.Fatal("spoofed command queued")
	}
}

func TestShotTraceReachesShooterAndOtherPlayer(t *testing.T) {
	battle, first, firstAddress := testServer(t)
	second, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer second.Close()
	world, err := simulation.LoadMap("testdata/Combat.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	battle.field = simulation.BuildField(world, simulation.DefaultBody())
	for i, address := range []*net.UDPAddr{firstAddress, second.LocalAddr().(*net.UDPAddr)} {
		id := uint32(i + 2)
		peer := &session{id: id, confirmed: true, spawnEpoch: 1, quantized: &quantizedPeer{}, addresses: map[string]*net.UDPAddr{"test": address}, state: protocol.PlayerState{ClientID: id, ObjectID: id + 10, HP: 100, Ammo: 30}}
		peer.motion.Position = simulation.Vec3{0, 1, float32(i * 10)}
		battle.sessions[id] = peer
		battle.players[id] = peer
	}
	battle.startMatch()
	if err = battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	for _, peer := range battle.sessions {
		for _, id := range []uint32{2, 3} {
			slot := battle.slotByClient[id]
			peer.quantized.interest.visible[slot] = true
			peer.quantized.ready[slot] = battle.wireSlots[slot].definition.Generation
		}
	}
	battle.recordHistory([]uint32{2, 3})
	if err = battle.updateShooting([]uint32{2, 3}, map[uint32]protocol.Command{2: {ClientID: 2, Sequence: 1, Buttons: 2, InputEpoch: battle.epoch}}); err != nil {
		t.Fatal(err)
	}
	for _, client := range []*net.UDPConn{first, second} {
		if readPacket(t, client).Type != protocol.DamageApplied {
			t.Fatal("damage event missing")
		}
	}
	battle.tick = 3
	if err = battle.flushCombatEvents(); err != nil {
		t.Fatal(err)
	}
	for _, client := range []*net.UDPConn{first, second} {
		p := readPacket(t, client)
		_, events, err := protocol.DecodeCombatEvents(p.Payload)
		if err != nil || len(events) != 1 {
			t.Fatal("trace missing", err)
		}
		trace, err := protocol.DecodeQuantizedTrace(events[0].Payload)
		if err != nil || trace.Slot != battle.slotByClient[2] || trace.Kind != 2 || trace.Endpoint[2] < 950 {
			t.Fatal("wrong trace", trace, err)
		}
	}
}

func TestFinalSnapshotIsReliable(t *testing.T) {
	battle := combatWorld(t)
	battle.tick = matchTicks - 1
	if err := battle.fixedUpdate(time.Now()); err != nil {
		t.Fatal(err)
	}
	if !battle.finalSent {
		t.Fatal("final result not queued")
	}
	for _, peer := range battle.sessions {
		data, err := peer.reliable.Bundle()
		if err != nil {
			t.Fatal(err)
		}
		entries, err := protocol.DecodeReliable(data)
		if err != nil {
			t.Fatal(err)
		}
		finals := 0
		for _, entry := range entries {
			if entry.Type != protocol.QuantizedSnapshot {
				continue
			}
			snapshot, err := protocol.DecodeDeltaSnapshot(entry.Payload)
			if err != nil || snapshot.Flags&2 == 0 {
				t.Fatal("invalid final state", err)
			}
			finals++
		}
		if finals != 1 {
			t.Fatal("final result count", finals)
		}
	}
}

func readDeltaPacket(t *testing.T, connection *net.UDPConn, peer *session) protocol.DeltaSnapshotData {
	t.Helper()
	for i := 0; i < 20; i++ {
		packet := readPacket(t, connection)
		if packet.Type == protocol.Reliable {
			entries, err := protocol.DecodeReliable(packet.Payload)
			if err != nil {
				t.Fatal(err)
			}
			for _, entry := range entries {
				peer.reliable.OnAck(entry.Sequence)
			}
			continue
		}
		if packet.Type != protocol.QuantizedSnapshot {
			t.Fatal("unexpected packet", packet.Type)
		}
		snapshot, err := protocol.DecodeDeltaSnapshot(packet.Payload)
		if err != nil {
			t.Fatal(err)
		}
		return snapshot
	}
	t.Fatal("no snapshot after reliable definitions")
	return protocol.DeltaSnapshotData{}
}
