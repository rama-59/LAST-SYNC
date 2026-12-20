// 負荷試験クライアントの接続、入力送信と受信処理を検証するテスト。

package loadbot

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"testing"
	"time"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
	"hkframework/battle/server"
	"hkframework/battle/simulation"
)

func TestLegacyWireCommandsAndJoin(t *testing.T) {
	payload, err := joinPayload(99)
	if err != nil {
		t.Fatal(err)
	}
	join, err := protocol.DecodeJoin(payload)
	if err != nil || join.Version != protocol.ProtocolVersion || join.Name != "loadbot-099" {
		t.Fatalf("invalid legacy handshake: %+v, %v", join, err)
	}
	commands := []protocol.Command{
		{ClientID: 2, Sequence: 1, Tick: 100, Move: [3]float32{-1, 0, 1}, Yaw: -45, Pitch: -20, Buttons: 2, ViewDelayTicks: 6, InputEpoch: 1},
		{ClientID: 2, Sequence: 2, Tick: 101, Move: [3]float32{1, 0, -1}, Yaw: 45, Pitch: 20, Buttons: 8, ViewDelayTicks: 6, InputEpoch: 1},
	}
	decoded, err := protocol.DecodeCommands(encodeCommands(commands), 2)
	if err != nil {
		t.Fatal(err)
	}
	for index := range commands {
		if decoded[index] != commands[index] {
			t.Fatalf("wire roundtrip mismatch: %+v", decoded)
		}
	}
}

func TestAdmissionProbeAndRejection(t *testing.T) {
	listener, err := net.ListenUDP("udp", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	connection, err := net.DialUDP("udp", nil, listener.LocalAddr().(*net.UDPAddr))
	if err != nil {
		t.Fatal(err)
	}
	defer connection.Close()
	client := bot{connection: connection}
	challenge := []byte{255, 254, 253, 252, 251, 250, 249, 248}
	client.message(protocol.Ping, challenge, time.Now())
	if client.admissionError != nil {
		t.Fatal(client.admissionError)
	}
	if err := listener.SetReadDeadline(time.Now().Add(time.Second)); err != nil {
		t.Fatal(err)
	}
	buffer := make([]byte, 128)
	size, _, err := listener.ReadFromUDP(buffer)
	if err != nil {
		t.Fatal(err)
	}
	packet, err := protocol.DecodePacket(buffer[:size])
	if err != nil {
		t.Fatal(err)
	}
	if packet.Type != protocol.Pong {
		t.Fatal("probe response is not Pong")
	}
	if !bytes.Equal(packet.Payload, challenge) {
		t.Fatal("opaque probe changed")
	}
	client.message(protocol.Ping, challenge[:7], time.Now())
	if client.result.InvalidPackets != 1 {
		t.Fatal("malformed probe was accepted")
	}
	client.message(protocol.Reject, []byte{4, 0, 31, 0, 0, 0, 0, 0, 0, 0, 0}, time.Now())
	if client.admissionError == nil {
		t.Fatal("high latency rejection was ignored")
	}
	if client.admissionError.Error() != "battle admission rejected: high latency" {
		t.Fatal(client.admissionError)
	}
	if client.result.Joined {
		t.Fatal("probe or rejection admitted the client")
	}
}

func TestDelayedHandshakeDoesNotResetClock(t *testing.T) {
	client := bot{result: BotResult{Joined: true, ClientID: 2}, tick: 100, tickAt: time.Now()}
	payload, err := protocol.EncodeJoinAck(protocol.JoinAck{ClientID: 3, ServerTick: 10, Name: "old"})
	if err != nil {
		t.Fatal(err)
	}
	client.message(protocol.HandshakeAck, payload, time.Now())
	if client.tick != 100 || client.result.ClientID != 2 {
		t.Fatal("delayed handshake changed established client")
	}
}

func TestProcessedSequence16Wrap(t *testing.T) {
	client := bot{sequence: 65536}
	client.recordProcessed(65535)
	client.recordProcessed(0)
	if client.result.LastProcessed != 65536 {
		t.Fatal("processed input wrap lost", client.result.LastProcessed)
	}
	client.recordProcessed(65534)
	if client.result.LastProcessed != 65536 {
		t.Fatal("old processed number applied")
	}
}

func TestDutyFireCadenceAndOffPeriod(t *testing.T) {
	start := time.Unix(0, 0)
	client := bot{started: start, config: Config{FireMode: "duty", FireRate: 10, FireDuty: 0.35, FireCycle: 4 * time.Second}}
	for _, probe := range []struct {
		at   time.Duration
		want bool
	}{
		{0, true}, {50 * time.Millisecond, false}, {100 * time.Millisecond, true}, {1500 * time.Millisecond, false}, {3999 * time.Millisecond, false}, {4 * time.Second, true},
	} {
		if got := client.requestFire(start.Add(probe.at), true); got != probe.want {
			t.Fatalf("at %v: got %v want %v", probe.at, got, probe.want)
		}
	}
	client.config.FireDuty = 0
	if client.requestFire(start.Add(5*time.Second), true) {
		t.Fatal("duty0 fired")
	}
}

func TestUDPAdmissionSnapshotsInputsAndMetrics(t *testing.T) {
	for _, capacity := range []int{1, 3} {
		for _, mode := range []string{"quantized"} {
			t.Run(fmt.Sprint(capacity)+mode, func(t *testing.T) { verifyUDP(t, capacity, mode) })
		}
	}
}

func TestUDPQuantizedHundredClients(t *testing.T) {
	verifyUDP(t, 100, "quantized")
}

func TestQuantizedBotBaselineRecoveryAndGeneration(t *testing.T) {
	now := time.Now()
	client := bot{started: now, result: BotResult{Joined: true, ClientID: 2}, deltaHistory: &snapshots.History{StreamID: 1}}
	definition := protocol.SlotDefinition{Slot: 3, Generation: 9, Active: true, Scoped: true, ClientID: 70000, ObjectID: 8}
	state := protocol.PublicState{Position: [3]int32{1042, 105, -1000}, Alive: true, Yaw: 17}
	record, err := protocol.EncodeDeltaPublicRecord(3, 9, state, protocol.PublicState{}, 0, true, false)
	if err != nil {
		t.Fatal(err)
	}
	packet := func(tick uint32) []byte {
		data, _, err := protocol.EncodeDeltaSnapshot(tick, 1000, 1, 0, 1, 0, protocol.OwnState{Generation: 1, Sequence: 99, HP: 100, Ammo: 30}, [][]byte{record})
		if err != nil {
			t.Fatal(err)
		}
		return data
	}
	client.message(protocol.QuantizedSnapshot, packet(10), now)
	if client.result.DeltaFailures != 1 || client.publicKnown[3] {
		t.Fatal("missing definition applied")
	}
	definitions, _ := protocol.EncodeVisibilityDefinitions([]protocol.SlotDefinition{definition})
	client.message(protocol.EntityDefinitions, definitions, now)
	client.message(protocol.QuantizedSnapshot, packet(13), now)
	if !client.publicKnown[3] || client.publicStates[3] != state || client.result.LastProcessed != 99 {
		t.Fatal("full record did not recover")
	}
	client.message(protocol.QuantizedSnapshot, packet(11), now)
	client.message(protocol.QuantizedSnapshot, packet(13), now)
	if client.publicTicks[3] != 13 {
		t.Fatal("stale rollback")
	}
	definition.Generation++
	definitions, _ = protocol.EncodeVisibilityDefinitions([]protocol.SlotDefinition{definition})
	client.message(protocol.EntityDefinitions, definitions, now)
	client.message(protocol.QuantizedSnapshot, packet(14), now)
	if client.publicKnown[3] {
		t.Fatal("old generation applied")
	}
	definition.Active = false
	definition.Generation++
	definitions, _ = protocol.EncodeVisibilityDefinitions([]protocol.SlotDefinition{definition})
	client.message(protocol.EntityDefinitions, definitions, now)
	if client.definitions[3].Active {
		t.Fatal("retirement ignored")
	}
}

func TestUDPQuantizedStaggered(t *testing.T) {
	verifyUDP(t, 100, "quantized", server.DeliveryOptions{Stagger: true})
}

func TestUDPQuantizedBundled(t *testing.T) {
	verifyUDP(t, 100, "quantized", server.DeliveryOptions{Stagger: true, Events: true})
}

func TestUDPQuantizedInterestAndSplit(t *testing.T) {
	verifyUDP(t, 100, "quantized", server.DeliveryOptions{Stagger: true, Events: true, AOI: true, Split: true, Batch: true})
}

func TestUDPQuantizedDelta(t *testing.T) {
	verifyUDP(t, 100, "quantized", server.DeliveryOptions{Stagger: true, Events: true, AOI: true, Split: true, Batch: true, Delta: true})
}

func verifyUDP(t *testing.T, capacity int, mode string, delivery ...server.DeliveryOptions) {
	if capacity > 3 && os.Getenv("HK_RUN_LOAD_TESTS") != "1" {
		t.Skip("explicit HK_RUN_LOAD_TESTS=1 required for load tests")
	}
	world, err := simulation.LoadMap("../../server/testdata/Combat.hkmap")
	if err != nil {
		t.Fatal(err)
	}
	version := uint16(protocol.ProtocolVersion)
	if mode == "batched" {
		version = protocol.ProtocolVersion
	}
	if mode == "quantized" {
		version = protocol.QuantizedProtocolVersion
	}
	constructor := server.New
	requested := max(2, capacity)
	if capacity > protocol.MaxPlayers {
		constructor = server.NewLoadTest
		requested = capacity
	}
	battle, err := constructor(world, simulation.DefaultBody(), capacity, capacity, server.DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	if err = battle.SetCombatEventVersion(version); err != nil {
		t.Fatal(err)
	}
	if len(delivery) > 0 {
		if err = battle.SetDeliveryOptions(delivery[0]); err != nil {
			t.Fatal(err)
		}
	}
	var metrics bytes.Buffer
	if err = battle.EnableMetrics(&metrics, 100*time.Millisecond); err != nil {
		t.Fatal(err)
	}
	connection, err := net.ListenUDP("udp", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer connection.Close()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() { done <- battle.Run(ctx, connection) }()
	botWarmup := 100 * time.Millisecond
	if mode == "quantized" {
		// 版28のサイズ検証は接続直後の定義通知も含め、除外区間を作らない。
		botWarmup = 0
	}
	delta := true
	if len(delivery) > 0 {
		delta = true
	}
	result, err := Run(ctx, Config{SnapshotDelta: delta, Address: connection.LocalAddr().String(), Bots: requested, Duration: 3 * time.Second, Warmup: botWarmup, Seed: 1, EventMode: mode})
	cancel()
	if serverErr := <-done; serverErr != nil {
		t.Fatal(serverErr)
	}
	if err != nil {
		t.Fatal(err)
	}
	if result.Joined != capacity || result.Unjoined != requested-capacity {
		t.Fatalf("admission mismatch: mode=%s requested=%d expected=%d joined=%d unjoined=%d first_bot=%+v", mode, requested, capacity, result.Joined, result.Unjoined, result.Bots[0])
	}
	for _, bot := range result.Bots {
		if bot.Error != "" || bot.InvalidPackets != 0 {
			t.Fatalf("invalid UDP client: %+v", bot)
		}
		if bot.Joined {
			if delta {
				if bot.DeltaPages == 0 {
					t.Fatal("delta pages not restored", bot)
				}
				if bot.DeltaFailures != 0 {
					t.Fatal("delta restore failed", bot)
				}
			}
			if bot.Snapshots == 0 || bot.ShotTraces == 0 {
				t.Fatalf("game input/snapshot/shooting path not exercised: %+v", bot)
			}
			if mode == "quantized" {
				if bot.LastProcessed == 0 {
					t.Fatalf("own input sequence missing for client %d", bot.ClientID)
				}
				if bot.PublicRecordsApplied == 0 || bot.DefinitionsReceived == 0 {
					t.Fatalf("quantized public/definition path not exercised: %+v", bot)
				}
				if bot.MaxDatagram > protocol.MaxEventDatagram {
					t.Fatalf("oversize received datagram: %+v", bot)
				}
			} else if bot.ClientID < 2+protocol.MaxPlayers {
				if bot.LastProcessed == 0 {
					t.Fatal("included client input not acknowledged")
				}
			} else {
				if bot.LastProcessed != 0 {
					t.Fatal("omitted client unexpectedly included in snapshot")
				}
			}
		}
	}
	var report struct {
		Clients     map[string]any `json:"clients"`
		MaxDatagram int            `json:"max_udp_datagram_bytes"`
		Diagnostics struct {
			Clients map[string]struct {
				NewInputs uint64 `json:"new_inputs"`
			} `json:"simulated_clients"`
		} `json:"diagnostics"`
	}
	if err := json.Unmarshal(metrics.Bytes(), &report); err != nil {
		t.Fatal(err)
	}
	if len(report.Clients) != capacity {
		t.Fatalf("incorrect successful-send accounting: %+v", report)
	}
	if mode == "quantized" {
		if report.MaxDatagram <= 0 || report.MaxDatagram > protocol.MaxEventDatagram {
			t.Fatalf("quantized datagram cap violated: %+v", report)
		}
	}

	if len(report.Diagnostics.Clients) != capacity {
		t.Fatal("simulation not applied to all connected clients")
	}
	for _, client := range report.Diagnostics.Clients {
		if client.NewInputs == 0 {
			t.Fatal("client simulation did not process new inputs")
		}
	}
}

// TestMatchBotSelectsAssignedTerrain は同一のBot起動でも、参加先ごとの地形を使うことを検証する。
func TestMatchBotSelectsAssignedTerrain(t *testing.T) {
	cfg := Config{PlayMatch: true, Terrains: map[uint64]*PlayMap{7: {Fingerprint: 7}, 9: {Fingerprint: 9}}}
	for _, id := range []uint64{7, 9, 11} {
		b := bot{config: cfg}
		ack, err := protocol.EncodeJoinAck(protocol.JoinAck{ClientID: 3, Name: "bot", ServerTick: 10, MapFingerprint: id})
		if err != nil {
			t.Fatal(err)
		}
		b.message(protocol.HandshakeAck, ack, time.Now())
		if b.config.Terrain != cfg.Terrains[id] || b.result.Joined != (id != 11) || b.play.wrongMap != (id == 11) || cfg.Terrain != nil {
			t.Fatal(id)
		}
	}
}
