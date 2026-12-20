package server

import (
	"encoding/binary"
	"math"
	"testing"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// ringTestMap は床面 Y=12 の検証用マップと任意の衝突物を作る。
func ringTestMap(objects ...simulation.MapObject) simulation.MapData {
	return simulation.MapData{Objects: append([]simulation.MapObject{{
		Position: simulation.Vec3{0, 11, 0}, Scale: simulation.Vec3{1, 1, 1},
		CollisionHalf: simulation.Vec3{500, 1, 500}, Collision: true, Ground: true,
	}}, objects...)}
}

// TestRingCentersGroundAndClearance は宙、壁、低天井、両側の壁、範囲外を抽選対象から除く。
func TestRingCentersGroundAndClearance(t *testing.T) {
	for _, test := range []struct {
		name        string
		spawn       simulation.Vec3
		obstacles   []simulation.MapObject
		unsupported bool
		valid       bool
	}{
		{name: "elevated", spawn: simulation.Vec3{100, 13.00003, -40}, valid: true},
		{name: "airborne", spawn: simulation.Vec3{100, 20, -40}},
		{name: "unsupported", spawn: simulation.Vec3{100, 13, -40}, unsupported: true},
		{name: "embedded-floor", spawn: simulation.Vec3{100, 12.9, -40}},
		{name: "outside-ring", spawn: simulation.Vec3{411, 13, 0}},
		{name: "unrepresentable", spawn: simulation.Vec3{0, 4000, 0}},
		{name: "wall", spawn: simulation.Vec3{0, 13, 0}, obstacles: []simulation.MapObject{{Position: simulation.Vec3{.2, 13, 0}, CollisionHalf: simulation.Vec3{.3, 2, 2}}}},
		{name: "ceiling", spawn: simulation.Vec3{0, 13, 0}, obstacles: []simulation.MapObject{{Position: simulation.Vec3{0, 14, 0}, CollisionHalf: simulation.Vec3{2, .1, 2}}}},
		{name: "opposing-walls", spawn: simulation.Vec3{0, 13, 0}, obstacles: []simulation.MapObject{
			{Position: simulation.Vec3{-.5, 13, 0}, CollisionHalf: simulation.Vec3{.2, 2, 2}},
			{Position: simulation.Vec3{.5, 13, 0}, CollisionHalf: simulation.Vec3{.2, 2, 2}},
		}},
	} {
		t.Run(test.name, func(t *testing.T) {
			for i := range test.obstacles {
				test.obstacles[i].Scale = simulation.Vec3{1, 1, 1}
				test.obstacles[i].Collision = true
			}
			world := ringTestMap(test.obstacles...)
			world.Objects[0].Ground = !test.unsupported
			world.Objects = append(world.Objects, simulation.MapObject{Type: simulation.PlayerSpawnObject, Position: test.spawn})
			s, err := New(world, simulation.DefaultBody(), 100, 0, DefaultSettings())
			if err != nil {
				t.Fatal(err)
			}
			centers := s.ringCenters()
			if (len(centers) == 1) != test.valid {
				t.Fatalf("centers=%v valid=%v", centers, test.valid)
			}
			if test.valid && centers[0] != (simulation.Vec3{100, 12, -40}) {
				t.Fatal("lost grounded floor elevation", centers)
			}
		})
	}
}

// TestRingStatusWaitAndTickWrap は未開始時の円と uint32 をまたぐ試合時計を検証する。
func TestRingStatusWaitAndTickWrap(t *testing.T) {
	s := prepareModeTestWorker(t, battleRoyale)
	transport, receiver, address := testServer(t)
	s.connection = transport.connection
	ids := s.sortedPlayerIDs()
	peer := s.players[ids[0]]
	peer.addresses[address.String()] = address
	if err := s.ensureDeltaPeer(peer); err != nil {
		t.Fatal(err)
	}
	s.admission.ringFinal = simulation.Vec3{-100, 12, 200}
	s.startTick = ^uint32(0) - 100
	for _, test := range []struct {
		started bool
		elapsed uint32
		radius  uint16
		x       int16
	}{
		{false, ringWaitTicks + ringShrinkTicks, 4100, 0},
		{true, 100, 4100, 0}, // server.tick==0 でも確定状態は最大 uint32。
		{true, ringWaitTicks, 4100, 0},
		{true, ringWaitTicks + ringShrinkTicks/2, 2050, -500},
		{true, ringWaitTicks + ringShrinkTicks, 0, -1000},
	} {
		s.started = test.started
		s.tick = s.startTick + test.elapsed + 1
		if err := s.sendModeStatus([]uint32{peer.id}, ids); err != nil {
			t.Fatal(err)
		}
		payload := readPacket(t, receiver).Payload
		if binary.BigEndian.Uint32(payload[8:12]) != s.tick-1 || binary.BigEndian.Uint16(payload[19:21]) != test.radius || int16(binary.BigEndian.Uint16(payload[22:24])) != test.x {
			t.Fatal("wait/wrap geometry mismatch", test, payload)
		}
	}
}

// TestRingPrepareCandidates は全候補の選択資格、重複排除、失敗時の原子性とリセットを検証する。
func TestRingPrepareCandidates(t *testing.T) {
	s := prepareModeTestWorker(t, battleRoyale)
	candidates := s.ringCenters()
	if len(candidates) != 100 {
		t.Fatal("authored candidates", len(candidates))
	}
	selected := false
	for _, center := range candidates {
		selected = selected || center == s.admission.ringFinal
	}
	if !selected {
		t.Fatal("selected point is not grounded authored spawn", s.admission.ringFinal)
	}
	// 同位置の登録とプレイヤーの現在地は候補や重みに影響しない。
	s.spawns = append(s.spawns, s.spawns[0])
	for _, p := range s.players {
		p.motion.Position = s.spawns[0].Position
	}
	if len(s.ringCenters()) != len(candidates) {
		t.Fatal("duplicate or live players biased candidates")
	}
	if !s.handleControl("lobby-reset") || s.admission.ringFinal != (simulation.Vec3{}) {
		t.Fatal("stale ring survived reset")
	}
	mapBefore := s.mapData.Name
	catalog := s.mapCatalog[battleRoyale.mapID()]
	for i := range catalog.spawns {
		catalog.spawns[i].Position[1] += 100
	}
	if s.handleControl("lobby-prepare bad-ring 100 100 60000 0 0 copper-basin-100 mode=5") || s.admission.active || s.mapData.Name != mapBefore {
		t.Fatal("invalid ring prepare changed worker")
	}
}

// TestRingNestedAndDamage は原点以外への移動、円の包含と閉鎖時の全員へのダメージを検証する。
func TestRingNestedAndDamage(t *testing.T) {
	s := &Server{admission: admission{mode: battleRoyale, ringFinal: simulation.Vec3{300, 12, -100}}, started: true}
	previous, previousRadius := simulation.Vec3{}, float32(ringInitialRadius)
	for elapsed := uint32(0); elapsed <= ringWaitTicks+ringShrinkTicks; elapsed += protocol.TicksPerSecond {
		center, radius := s.ringCenter(elapsed), ringRadius(elapsed)
		dx, dz := center[0]-previous[0], center[2]-previous[2]
		if math.Sqrt(float64(dx*dx+dz*dz))+float64(radius) > float64(previousRadius)+.0001 {
			t.Fatal("ring escaped previous ring", elapsed)
		}
		previous, previousRadius = center, radius
	}
	if previous != s.admission.ringFinal || previousRadius != 0 {
		t.Fatal("final ring", previous, previousRadius)
	}
	s.tick = ringWaitTicks + ringShrinkTicks*3/4
	center := s.ringCenter(s.tick)
	s.players = map[uint32]*session{
		1: {id: 1, motion: simulation.Motion{Position: center}, state: protocol.PlayerState{HP: 100}},
		2: {id: 2, motion: simulation.Motion{Position: simulation.Vec3{}}, state: protocol.PlayerState{HP: 100}},
	}
	s.updateBattleRoyale([]uint32{1, 2})
	if s.players[1].state.HP != 100 || s.players[2].state.HP != 90 {
		t.Fatal("damage did not use current XZ center")
	}
	s.tick = ringWaitTicks + ringShrinkTicks
	s.players[1].motion.Position = s.admission.ringFinal
	s.updateBattleRoyale([]uint32{1, 2})
	if s.players[1].state.HP != 90 || s.players[2].state.HP != 80 {
		t.Fatal("zero radius must damage even final center")
	}
}

// TestRingStatusMatchesDamageTick は固定更新後の UDP 表示と実際のダメージを同じ状態 tick で照合する。
func TestRingStatusMatchesDamageTick(t *testing.T) {
	s := prepareModeTestWorker(t, battleRoyale)
	transport, receiver, address := testServer(t)
	s.connection = transport.connection
	ids := s.sortedPlayerIDs()
	peer := s.players[ids[0]]
	peer.addresses[address.String()] = address
	if err := s.ensureDeltaPeer(peer); err != nil {
		t.Fatal(err)
	}
	s.admission.ringFinal = simulation.Vec3{300, 12, -100}
	s.tick = ringWaitTicks + ringShrinkTicks*3/4
	for _, p := range s.players {
		p.motion.Position = simulation.Vec3{0, 1, 0}
	}
	stateTick := s.tick
	s.updateRules(ids)
	if peer.state.HP != 90 {
		t.Fatal("missing authoritative damage")
	}
	s.tick++
	if err := s.sendModeStatus([]uint32{peer.id}, ids); err != nil {
		t.Fatal(err)
	}
	packet := readPacket(t, receiver)
	if binary.BigEndian.Uint32(packet.Payload[8:12]) != stateTick || binary.BigEndian.Uint16(packet.Payload[19:21]) != 1025 || int16(binary.BigEndian.Uint16(packet.Payload[22:24])) != 2250 {
		t.Fatal("status did not describe damage tick", packet.Payload)
	}
	// 終了時の追加情報も従来の信頼送信で結果より先に保持する。
	s.ended = true
	if err := s.sendModeStatus([]uint32{peer.id}, ids); err != nil {
		t.Fatal(err)
	}
	if len(peer.quantized.finalModeStatus) != 38 {
		t.Fatal("final BR center lost")
	}
	if err := s.flushFinalSnapshots([]uint32{peer.id}, time.Now()); err != nil {
		t.Fatal(err)
	}
}
