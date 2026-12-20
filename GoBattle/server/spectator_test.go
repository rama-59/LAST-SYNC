package server

import (
	"encoding/binary"
	"testing"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// TestPersonalDamageAndReconnect は有効 HP ダメージだけを加算し、死亡・再接続後も本人の戦績を保持する。
func TestPersonalDamageAndReconnect(t *testing.T) {
	s := prepareModeTestWorker(t, battleRoyale)
	ids := s.sortedPlayerIDs()
	a, b, c := s.players[ids[0]], s.players[ids[1]], s.players[ids[2]]
	b.state.HP = 17
	for i := 0; i < 3; i++ {
		if err := s.damage(a, b, b.motion.Position); err != nil {
			t.Fatal(err)
		}
	}
	if a.damageDealt != 17 || a.state.Kills != 1 || b.damageDealt != 0 || s.spectatorTarget(b) != a {
		t.Fatal("overkill or personal credit", a.damageDealt, a.state.Kills)
	}
	if err := s.damage(a, a, a.motion.Position); err != nil || a.state.HP != 100 || a.damageDealt != 17 {
		t.Fatal("self damage counted", err)
	}
	a.team, c.team = 1, 1
	if err := s.damage(a, c, c.motion.Position); err != nil || c.state.HP != 100 || a.damageDealt != 17 {
		t.Fatal("team damage counted", err)
	}
	a.team, c.team = 0, 0
	a.state.HP = 3
	if err := s.damage(c, a, a.motion.Position); err != nil {
		t.Fatal(err)
	}
	if s.spectatorTarget(b) != c {
		t.Fatal("killer chain was not followed")
	}
	if err := s.damage(a, c, c.motion.Position); err != nil || a.damageDealt != 17 || c.state.HP != 100 {
		t.Fatal("dead attacker gained damage", err)
	}
	member := s.admission.findClient(a.id)
	s.remove(a)
	rejoined, err := s.createSession(a.join, member, time.Now())
	if err != nil || rejoined == nil || rejoined.damageDealt != 17 || rejoined.state.Kills != 1 || rejoined.killerID != c.id || s.spectatorTarget(rejoined) != c {
		t.Fatal("personal score or target lost on reconnect", err)
	}
	before := c.damageDealt
	s.eliminate(c)
	if c.damageDealt != before || c.killerID != 0 || s.spectatorTarget(b).id != ids[3] {
		t.Fatal("environment credit or deterministic fallback")
	}
	s.startMatch()
	if rejoined.damageDealt != 0 || rejoined.killerID != 0 || rejoined.spectatorTargetID != 0 {
		t.Fatal("new match retained score or target")
	}
}

// TestSpectatorTargetModesAndCycles は BR の循環・切断を解決し、TDM 復活と旧モードの挙動を守る。
func TestSpectatorTargetModesAndCycles(t *testing.T) {
	s, ids := interestFixture(4)
	s.admission.mode = battleRoyale
	a, b, c, d := s.players[ids[0]], s.players[ids[1]], s.players[ids[2]], s.players[ids[3]]
	a.state.LifeState, b.state.LifeState = 1, 1
	a.killerID, b.killerID = b.id, a.id
	delete(s.sessions, c.id)
	if s.spectatorTarget(a) != d {
		t.Fatal("cycle or disconnected fallback")
	}
	d.state.LifeState = 1
	if s.spectatorTarget(a) != nil || a.spectatorTargetID != 0 {
		t.Fatal("no connected survivor")
	}
	s.started = true
	if s.spectatorTarget(a) != c {
		t.Fatal("cannot spectate the disconnected survivor of an active BR")
	}
	b.state.LifeState = 0
	a.killerID = b.id
	for mode := matchMode(0); mode < battleRoyale; mode++ {
		s.admission.mode = mode
		a.spectatorTargetID = b.id
		if s.spectatorTarget(a) != nil || a.spectatorTargetID != 0 {
			t.Fatal("non-BR mode retained a spectator target", mode)
		}
	}
	s = prepareModeTestWorker(t, 1)
	ids = s.sortedPlayerIDs()
	a, b = s.players[ids[0]], s.players[ids[1]]
	b.state.HP = 1
	if err := s.damage(a, b, b.motion.Position); err != nil || b.killerID != a.id ||
		b.spectatorTargetID != 0 || s.spectatorTarget(b) != nil {
		t.Fatal("TDM kill", err)
	}
	s.tick = b.respawnAt
	s.updateRules(ids)
	if s.spectatorTarget(b) != nil || b.killerID != 0 || b.spectatorTargetID != 0 {
		t.Fatal("respawn retained spectating")
	}
}

// TestSpectatorInterestTracksMovingView は観戦先の位置・向きで選定し、本人の非公開状態と最優先枠を保持する。
func TestSpectatorInterestTracksMovingView(t *testing.T) {
	s, ids := interestFixture(40)
	s.admission.mode = battleRoyale
	options := DefaultInterestOptions()
	options.MaxOthers, options.NearEnter, options.NearExit = 2, 1, 1
	options.FarEnter, options.FarExit, options.LingerTicks = 20, 20, 0
	setTestInterest(t, s, options)
	a, b, c := s.players[ids[0]], s.players[ids[39]], s.players[ids[1]]
	a.state.LifeState, a.killerID = 1, b.id
	a.motion.Position, b.motion.Position = simulation.Vec3{}, simulation.Vec3{100, 0, 0}
	b.state.Yaw = 90
	c.motion.Position = simulation.Vec3{110, 0, 0}
	s.selectInterest(a, ids)
	order := a.quantized.interest.order
	if len(order) != 3 || order[0] != s.slotByClient[a.id] || order[1] != s.slotByClient[b.id] || order[2] != s.slotByClient[c.id] {
		t.Fatal("target view not used", order)
	}
	for _, id := range ids[1:39] {
		s.players[id].motion.Position = simulation.Vec3{200, 0, 0}
		index := s.slotByClient[id]
		a.quantized.interest.visible[index] = true
		a.quantized.interest.generations[index] = s.wireSlots[index].definition.Generation
	}
	b.motion.Position, b.state.Yaw = simulation.Vec3{200, 0, 0}, -90
	s.tick++
	s.selectInterest(a, ids)
	order = a.quantized.interest.order
	if len(order) != 3 || order[1] != s.slotByClient[b.id] || a.motion.Position != (simulation.Vec3{}) || a.state.LifeState != 1 {
		t.Fatal("crowding displaced target or modified owner", order)
	}
	// TDMの死亡中も自分の位置を観測原点にし、遠方の撃破者の周囲は送らない。
	for _, mode := range []matchMode{0, 1, 2, 3, 4, battleRoyale} {
		s.admission.mode = mode
		if mode == battleRoyale {
			a.state.LifeState = 0
		}
		s.tick++
		s.selectInterest(a, ids)
		if len(a.quantized.interest.order) != 1 {
			t.Fatal("own AOI was replaced", mode)
		}
	}
}

// TestPersonalStatusPeriodicAndFinalUDP は各受信者の値・長さと終了時の信頼送信順序を実 UDP で確認する。
func TestPersonalStatusPeriodicAndFinalUDP(t *testing.T) {
	for _, mode := range []matchMode{4, battleRoyale} {
		s := prepareModeTestWorker(t, mode)
		transport, receiver, address := testServer(t)
		s.connection = transport.connection
		ids := s.sortedPlayerIDs()
		a, b := s.players[ids[0]], s.players[ids[1]]
		for i, p := range []*session{a, b} {
			p.addresses[address.String()] = address
			if err := s.ensureDeltaPeer(p); err != nil {
				t.Fatal(err)
			}
			p.reliable = protocol.ReliableChannel{}
			p.damageDealt, p.state.Kills = uint32(123+i), uint16(4+i)
			p.state.Deaths = uint16(2 + i)
		}
		if mode != battleRoyale {
			left := s.players[ids[len(ids)-1]]
			left.state.Kills, left.state.Deaths = 23, 11
			s.remove(left)
		}
		b.state.LifeState, b.killerID = 1, a.id
		if err := s.sendModeStatus(ids[:2], ids); err != nil {
			t.Fatal(err)
		}
		for _, p := range []*session{a, b} {
			packet := readPacket(t, receiver)
			body := packet.Payload
			length, targetOffset := 26+9*len(ids), 22+9*len(ids)
			if mode == battleRoyale {
				length, targetOffset = 38, 34
			}
			var wantTarget uint32
			if mode == battleRoyale && p == b {
				wantTarget = a.id
			}
			if packet.Type != protocol.MatchModeStatus || len(body) != length || binary.BigEndian.Uint64(body[:8]) != p.quantized.delta.StreamID || binary.BigEndian.Uint32(body[targetOffset:]) != wantTarget {
				t.Fatal("personal status layout", mode, body)
			}
			if mode == battleRoyale && (binary.BigEndian.Uint32(body[28:32]) != p.damageDealt || binary.BigEndian.Uint16(body[32:34]) != p.state.Kills) {
				t.Fatal("spectated score leaked into personal status")
			}
			if mode != battleRoyale {
				for i, id := range ids {
					row := body[22+i*9:]
					if binary.BigEndian.Uint32(row) != id || row[4] != s.players[id].team || binary.BigEndian.Uint16(row[5:7]) != s.players[id].state.Kills || binary.BigEndian.Uint16(row[7:9]) != s.players[id].state.Deaths {
						t.Fatal("roster score mismatch", id)
					}
				}
			}
			encoded, err := protocol.EncodePacket(packet)
			if err != nil || len(encoded) > 1200 {
				t.Fatal("status MTU", len(encoded), err)
			}
		}
		s.ended = true
		if err := s.sendModeStatus(ids[:1], ids); err != nil {
			t.Fatal(err)
		}
		a.quantized.finalPayloads = [][]byte{{3}}
		if err := s.flushFinalSnapshots(ids[:1], time.Now()); err != nil {
			t.Fatal(err)
		}
		bundle, err := a.reliable.Bundle()
		if err != nil {
			t.Fatal(err)
		}
		if err := s.send(a, protocol.Reliable, bundle); err != nil {
			t.Fatal(err)
		}
		packet := readPacket(t, receiver)
		entries, err := protocol.DecodeReliable(packet.Payload)
		if err != nil || len(entries) != 2 || entries[0].Type != protocol.MatchModeStatus || entries[1].Type != protocol.QuantizedSnapshot {
			t.Fatal("final order", err, entries)
		}
		if mode == battleRoyale && binary.BigEndian.Uint32(entries[0].Payload[28:32]) != a.damageDealt {
			t.Fatal("final personal damage missing")
		}
	}
}

// TestSpectatorSnapshotKeepsOwnStateOverUDP は満員の実送信で対象を最初のページに含め、本人の HP・座標と分離する。
func TestSpectatorSnapshotKeepsOwnStateOverUDP(t *testing.T) {
	s := prepareModeTestWorker(t, battleRoyale)
	transport, receiver, address := testServer(t)
	s.connection = transport.connection
	ids := s.sortedPlayerIDs()
	s.tick = 3
	a, b := s.players[ids[0]], s.players[ids[99]]
	a.state.LifeState, a.state.HP, a.killerID = 1, 0, b.id
	a.motion.Position = simulation.Vec3{-300, 1, -300}
	for _, id := range ids[1:] {
		s.players[id].motion.Position = simulation.Vec3{100, 1, 100}
	}
	b.state.Yaw, b.state.Pitch = 132, 24
	a.addresses[address.String()] = address
	if err := s.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	if err := s.ensureDeltaPeer(a); err != nil {
		t.Fatal(err)
	}
	s.selectInterest(a, ids)
	if err := s.queueDefinitions(a, time.Now()); err != nil {
		t.Fatal(err)
	}
	for a.reliable.PendingCount() > 0 {
		bundle, err := a.reliable.Bundle()
		if err != nil {
			t.Fatal(err)
		}
		entries, err := protocol.DecodeReliable(bundle)
		if err != nil {
			t.Fatal(err)
		}
		a.reliable.OnAck(entries[len(entries)-1].Sequence)
	}
	if err := s.sendQuantizedSnapshots(ids, time.Now()); err != nil {
		t.Fatal(err)
	}
	packet := readPacket(t, receiver)
	for i := 0; packet.Type == protocol.Reliable && i < 20; i++ {
		packet = readPacket(t, receiver)
	}
	encoded, err := protocol.EncodePacket(packet)
	if err != nil || len(encoded) > 1200 {
		t.Fatal("snapshot MTU", len(encoded), err)
	}
	snapshot, err := protocol.DecodeDeltaSnapshot(packet.Payload)
	if err != nil || snapshot.Page != 0 || len(snapshot.Players) < 2 {
		t.Fatal("first snapshot page", err)
	}
	ownSlot := s.slotByClient[a.id]
	wantOwn, err := protocol.QuantizeOwn(s.playerSnapshot(a), ownSlot, s.wireSlots[ownSlot].definition.Generation)
	if err != nil || snapshot.Own != wantOwn {
		t.Fatal("own private state replaced", err)
	}
	wantTarget, err := protocol.QuantizePublic(s.playerSnapshot(b))
	if err != nil || snapshot.Players[0].Slot != ownSlot || snapshot.Players[1].Slot != s.slotByClient[b.id] || snapshot.Players[1].State != wantTarget {
		t.Fatal("target order, position or angles lost", err, snapshot.Players[:2])
	}
}
