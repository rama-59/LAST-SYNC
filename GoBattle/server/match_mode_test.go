package server

import (
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"net"
	"testing"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// mapID はモード単体テストで使う各人数に対応したマップを返す。
func (mode matchMode) mapID() string {
	if mode == battleRoyale {
		return "copper-basin-100"
	}
	if mode == 4 {
		return "tidal-terrace"
	}
	return "copper-yard"
}

// prepareModeTestWorker は本番カタログを読み、実際の管理コマンドで予約する。
func prepareModeTestWorker(t *testing.T, mode matchMode) *Server {
	t.Helper()
	return prepareModeTestWorkerOnMap(t, mode, mode.mapID())
}

// prepareModeTestWorkerOnMap は指定したマップで定員まで参加させて開始する。
func prepareModeTestWorkerOnMap(t *testing.T, mode matchMode, mapID string) *Server {
	t.Helper()
	world := simulation.MapData{Name: "initial", Objects: []simulation.MapObject{{Type: simulation.PlayerSpawnObject}}}
	s, err := New(world, simulation.DefaultBody(), 100, 0, DefaultSettings())
	if err != nil {
		t.Fatal(err)
	}
	if err := s.LoadMapCatalog("../../Data/Maps/server-catalog.json", simulation.DefaultBody()); err != nil {
		t.Fatal(err)
	}
	s.EnableLobby(nil, nil)
	for _, bad := range []string{"copper-yard mode=5", "copper-basin-100 mode=0", "copper-basin-100 mode=6", "missing mode=1"} {
		if s.handleControl("lobby-prepare bad 1 100 60000 0 0 "+bad) || s.admission.active || s.mapData.Name != "initial" {
			t.Fatal("partial prepare", bad)
		}
	}
	n := mode.capacity()
	if !s.handleControl(fmt.Sprintf("lobby-prepare match 1 %d 60000 0 0 %s mode=%d", n, mapID, mode)) {
		t.Fatal("prepare", mode)
	}
	now := time.Now()
	for i := 0; i < n; i++ {
		key := fmt.Sprintf("%032x", i+1)
		if !s.admission.admit(fmt.Sprint(i+1), key, -1) {
			t.Fatal("admit", i)
		}
		join := protocol.Join{Name: fmt.Sprintf("P%d", i)}
		if _, err := s.createSession(join, s.admission.members[key], now); err != nil {
			t.Fatal(err)
		}
	}
	absent := fmt.Sprintf("%032x", n+1)
	s.admission.members[absent] = &member{id: "left-before-start", joined: true}
	s.updateLobby(now)
	s.updateLobby(now.Add(10 * time.Second))
	if !s.started || s.admission.authorize(absent) != nil {
		t.Fatal("did not start at capacity")
	}
	return s
}

func TestThreeMinuteTeamMatchModes(t *testing.T) {
	for mode := matchMode(1); mode <= 4; mode++ {
		s := prepareModeTestWorker(t, mode)
		ids := s.sortedPlayerIDs()
		seen := map[simulation.Vec3]bool{}
		for i, id := range ids {
			p := s.players[id]
			pos := p.motion.Position
			if p.team != byte(1+i%2) || (pos[0] < 0) != (p.team == 1) || seen[pos] || !s.spawnSafe(simulation.MapObject{Position: pos}, id) {
				t.Fatal("unsafe starting team", mode, id, pos)
			}
			seen[pos] = true
		}
		if s.remainingTicks() != 10800 {
			t.Fatal("team clock")
		}
		if mode > 1 {
			friend := s.players[ids[2]]
			if err := s.damage(s.players[ids[0]], friend, friend.motion.Position); err != nil || friend.state.HP != 100 {
				t.Fatal("friendly fire", err)
			}
		}
		a, b := s.players[ids[0]], s.players[ids[1]]
		b.state.HP = 10
		if err := s.damage(a, b, b.motion.Position); err != nil {
			t.Fatal(err)
		}
		if b.state.LifeState != 1 || b.respawnAt != respawnTicks || a.state.Kills != 1 {
			t.Fatal("enemy kill")
		}
		s.tick = respawnTicks
		s.updateRules(ids)
		if b.state.LifeState != 0 || b.motion.Position[0] < 0 {
			t.Fatal("team respawn")
		}
		s.tick = 10798
		s.updateRules(ids)
		if s.ended {
			t.Fatal("early end")
		}
		s.tick++
		s.updateRules(ids)
		if !s.ended {
			t.Fatal("team time elapsed")
		}
		for _, p := range s.players {
			if p.state.Winner != (p.team == 1) {
				t.Fatal("team winner")
			}
		}
		if !s.handleControl("lobby-reset") || s.admission.mode != 0 || s.mapData.Name != "initial" || len(s.players) != 0 {
			t.Fatal("reset did not restore legacy map")
		}
	}
}

func TestBattleRoyaleRingEliminationAndReconnect(t *testing.T) {
	s := prepareModeTestWorker(t, battleRoyale)
	s.admission.ringFinal = simulation.Vec3{20, 0, 0}
	ids := s.sortedPlayerIDs()
	seen := map[simulation.Vec3]bool{}
	for _, p := range s.players {
		if seen[p.motion.Position] {
			t.Fatal("shared battle royale start")
		}
		seen[p.motion.Position] = true
	}
	if len(seen) != 100 || ringRadius(0) != 410 || ringRadius(ringWaitTicks+ringShrinkTicks/2) != 205 || ringRadius(ringWaitTicks+ringShrinkTicks) != 0 {
		t.Fatal("ring geometry")
	}
	winner, victim := s.players[ids[0]], s.players[ids[1]]
	winner.motion.Position = simulation.Vec3{}
	for _, id := range ids[1:] {
		p := s.players[id]
		p.motion.Position = simulation.Vec3{250, 1, 0}
		p.state.HP = 10
	}
	s.tick = ringWaitTicks
	s.updateRules(ids)
	if victim.state.HP != 10 {
		t.Fatal("initial ring harmed a player inside")
	}
	member := s.admission.findClient(victim.id)
	// クライアントが明示的に退出を通知した場合だけ、入場し直しても脱落のまま。
	if err := s.message(victim, nil, protocol.Disconnect, []byte{1}, time.Now()); err != nil {
		t.Fatal(err)
	}
	if victim.state.LifeState != 1 || victim.respawnAt != 0 {
		t.Fatal("explicit leave evaded elimination")
	}
	rejoined, err := s.createSession(victim.join, member, time.Now())
	if err != nil || rejoined == nil || rejoined.state.LifeState != 1 || rejoined.state.Deaths != 1 {
		t.Fatal("elimination lost on reconnect", err)
	}
	s.tick = ringWaitTicks + ringShrinkTicks/2
	s.updateRules(ids)
	if !s.ended || !winner.state.Winner || winner.state.Kills != 0 {
		t.Fatal("last survivor, no ring kill credit")
	}
	for _, id := range ids[1:] {
		p := s.players[id]
		if p.state.Deaths != 1 || p.respawnAt != 0 || p.state.Winner {
			t.Fatal("elimination", id)
		}
	}
}

// TestBattleRoyaleNetworkLoss は通常の無応答・配送失敗・通信エラーを明示退出と区別する。
func TestBattleRoyaleNetworkLoss(t *testing.T) {
	for _, reason := range []string{"timeout", "delivery", "client-timeout", "protocol-error"} {
		t.Run(reason, func(t *testing.T) {
			s := prepareModeTestWorker(t, battleRoyale)
			ids := s.sortedPlayerIDs()
			victim, observer := s.players[ids[1]], s.players[ids[0]]
			member := s.admission.findClient(victim.id)
			now := time.Now()
			for _, peer := range s.sessions {
				peer.lastReceive, peer.lastReliableSend = now, now
			}
			victim.state.HP, victim.state.Kills = 70, 3
			observer.motion.Position = simulation.Vec3{0, 50, 0}
			victim.motion.Position = simulation.Vec3{1, 50, 0}
			if err := s.ensureWireSlots(); err != nil {
				t.Fatal(err)
			}
			slot := s.slotByClient[victim.id]
			gen := s.wireSlots[slot].definition.Generation
			switch reason {
			case "timeout":
				victim.lastReceive = now.Add(-connectionTimeout)
			case "delivery":
				victim.deliveryFailed = true
			default:
				code := byte(3)
				if reason == "protocol-error" {
					code = 4
				}
				if err := s.message(victim, nil, protocol.Disconnect, []byte{code}, now); err != nil {
					t.Fatal(err)
				}
			}
			recipients, err := s.removeStaleSessions(now)
			if err != nil || len(recipients) != 99 || member.connected || victim.state.LifeState != 0 || victim.state.Deaths != 0 {
				t.Fatal("network loss was treated as forfeit", err)
			}
			// 切断前の入力を再生せず、重力・当たり判定・可視範囲を引き続き評価する。
			commands := s.applyInputs(ids)
			if _, ok := commands[victim.id]; ok || victim.motion.Position[1] >= 50 {
				t.Fatal("offline input or suspended physics")
			}
			s.recordHistory(ids)
			if sample, ok := s.history.At(victim.id, float64(s.tick)); !ok || !sample.Alive || sample.Position != victim.motion.Position {
				t.Fatal("missing hittable body")
			}
			s.delivery.Stagger = false
			if err := s.sendQuantizedSnapshots(recipients, now); err != nil {
				t.Fatal(err)
			}
			if !s.wireSlots[slot].cached.Alive || !s.wireSlots[slot].definition.Active || s.wireSlots[slot].definition.Generation != gen ||
				!observer.quantized.interest.visible[slot] {
				t.Fatal("disconnected body disappeared from other clients")
			}
			if err := s.damage(observer, victim, victim.motion.Position); err != nil {
				t.Fatal(err)
			}
			pos := victim.motion.Position
			back, err := s.createSession(victim.join, member, now)
			if err != nil || back == nil || back.id != victim.id || back.state.LifeState != 0 || back.state.Deaths != 0 ||
				back.state.HP != 60 || back.state.Kills != 3 || back.motion.Position != pos {
				t.Fatal("live rejoin did not retain damaged body", err)
			}
		})
	}
}

// TestBattleRoyaleOfflineElimination は回線が落ちている間のリング死・被弾死・参加権取り消しを検証する。
func TestBattleRoyaleOfflineElimination(t *testing.T) {
	for _, cause := range []string{"ring", "shot", "revoke"} {
		t.Run(cause, func(t *testing.T) {
			s := prepareModeTestWorker(t, battleRoyale)
			ids := s.sortedPlayerIDs()
			victim, attacker := s.players[ids[0]], s.players[ids[1]]
			member := s.admission.findClient(victim.id)
			s.remove(victim)
			victim.state.HP = 10
			switch cause {
			case "ring":
				victim.motion.Position = simulation.Vec3{500, 1, 0}
				s.tick = s.startTick + ringWaitTicks
				s.updateRules(ids)
			case "shot":
				if err := s.damage(attacker, victim, victim.motion.Position); err != nil {
					t.Fatal(err)
				}
				if attacker.state.Kills != 1 {
					t.Fatal("missing kill credit")
				}
			case "revoke":
				if !s.handleControl("lobby-revoke "+member.id) || !member.revoked {
					t.Fatal("revoke failed")
				}
			}
			if victim.state.LifeState != 1 || victim.state.Deaths != 1 || victim.respawnAt != 0 {
				t.Fatal("offline elimination lost")
			}
			if cause != "revoke" {
				back, err := s.createSession(victim.join, member, time.Now())
				if err != nil || back == nil || back.state.LifeState != 1 || back.state.Deaths != 1 || s.spectatorTarget(back) == nil {
					t.Fatal("rejoin revived an eliminated player", err)
				}
			}
		})
	}
}

func TestSelectedModeCountdownNeedsFullRoster(t *testing.T) {
	a := admission{}
	if !a.prepare("match", 2, 2, 60000, 10000, 0) {
		t.Fatal("prepare")
	}
	a.mode = 1
	one, two := &member{}, &member{}
	a.members["a"], a.members["b"] = one, two
	a.joined(one, 1, 0)
	a.joined(two, 2, 0)
	if a.update(0) != 0 || !a.countdown {
		t.Fatal("missing countdown")
	}
	a.left(two)
	if a.update(10000) != 0 || a.countdown {
		t.Fatal("short-handed start")
	}
	a.joined(two, 2, 12000)
	a.update(12000)
	if a.update(21999) != 0 || a.update(22000) != 1 {
		t.Fatal("countdown not restarted")
	}

	s := prepareModeTestWorker(t, battleRoyale)
	ids := s.sortedPlayerIDs()
	for _, p := range s.players {
		p.state.HP = 10
		p.motion.Position = simulation.Vec3{}
	}
	s.tick = ringWaitTicks + ringShrinkTicks
	s.updateRules(ids)
	if !s.ended {
		t.Fatal("closed ring failed to end match")
	}
	for _, p := range s.players {
		if p.state.Winner || p.state.HP != 0 {
			t.Fatal("simultaneous elimination")
		}
	}
}

func TestMatchModeHUDOverUDP(t *testing.T) {
	for _, mode := range []matchMode{4, battleRoyale} {
		s := prepareModeTestWorker(t, mode)
		socket, receiver, address := testServer(t)
		s.connection = socket.connection
		ids := s.sortedPlayerIDs()
		peer := s.players[ids[1]]
		peer.addresses[address.String()] = address
		if err := s.ensureDeltaPeer(peer); err != nil {
			t.Fatal(err)
		}
		s.tick = ringWaitTicks + ringShrinkTicks/2
		s.tick++ // sendModeStatus は直前に処理を終えた状態を送る。
		s.admission.ringFinal = simulation.Vec3{-123.4, 12.6, 87.8}
		if err := s.sendModeStatus([]uint32{peer.id}, ids); err != nil {
			t.Fatal(err)
		}
		packet := readPacket(t, receiver)
		body := packet.Payload
		if packet.Type != protocol.MatchModeStatus || len(body) < 22 || binary.BigEndian.Uint64(body[:8]) != peer.quantized.delta.StreamID ||
			binary.BigEndian.Uint32(body[8:12]) != s.tick-1 || body[12] != byte(mode) || body[13] != peer.team || int(body[18]) != len(ids) {
			t.Fatal("wrong status", body)
		}
		if mode == battleRoyale {
			if len(body) != 38 || binary.BigEndian.Uint16(body[19:21]) != 2050 || body[21] != 0 ||
				int16(binary.BigEndian.Uint16(body[22:24])) != -617 || int16(binary.BigEndian.Uint16(body[24:26])) != 63 || int16(binary.BigEndian.Uint16(body[26:28])) != 439 {
				t.Fatal("wrong ring", body)
			}
		} else {
			if len(body) != 26+len(ids)*9 || body[21] != byte(len(ids)) || binary.BigEndian.Uint16(body[19:21]) != 0 {
				t.Fatal("wrong roster", body)
			}
			for i, id := range ids {
				row := body[22+i*9:]
				if binary.BigEndian.Uint32(row) != id || row[4] != s.players[id].team {
					t.Fatal("incorrect team assignment", id)
				}
			}
		}
	}
}

func TestFinalModeStatusPrecedesReliableResult(t *testing.T) {
	s, ids := interestFixture(1)
	p := s.players[ids[0]]
	for i := 0; i < protocol.MaxReliableBacklog; i++ {
		if err := p.reliable.Queue(protocol.Chat, []byte{1}); err != nil {
			t.Fatal(err)
		}
	}
	p.quantized.finalModeStatus = []byte{2}
	p.quantized.finalPayloads = [][]byte{{3}}
	if err := s.flushFinalSnapshots(ids, time.Now()); err != nil || p.quantized.finalModeStatus == nil || len(p.quantized.finalPayloads) != 1 {
		t.Fatal("final status lost when busy", err)
	}
	p.reliable.OnAck(protocol.MaxReliableBacklog)
	if err := s.flushFinalSnapshots(ids, time.Now()); err != nil {
		t.Fatal(err)
	}
	bundle, err := p.reliable.Bundle()
	if err != nil {
		t.Fatal(err)
	}
	entries, err := protocol.DecodeReliable(bundle)
	if err != nil || len(entries) != 2 || entries[0].Type != protocol.MatchModeStatus || entries[1].Type != protocol.QuantizedSnapshot {
		t.Fatal("wrong reliable result order", entries, err)
	}
}

func TestCrowdedRoyaleSendsEveryPlayerOverUDP(t *testing.T) {
	s := prepareModeTestWorker(t, battleRoyale)
	transport, receiver, address := testServer(t)
	s.connection = transport.connection
	ids := s.sortedPlayerIDs()
	s.tick = 3
	for i, id := range ids {
		p := s.players[id]
		p.motion.Position = simulation.Vec3{float32(i % 10), 1, float32(i / 10)}
	}
	if err := s.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	p := s.players[ids[0]]
	if err := s.ensureDeltaPeer(p); err != nil {
		t.Fatal(err)
	}
	s.selectInterest(p, ids)
	if len(p.quantized.interest.order) != 100 {
		t.Fatal("missing dense players", len(p.quantized.interest.order))
	}
	if err := s.queueDefinitions(p, time.Now()); err != nil {
		t.Fatal(err)
	}
	for p.reliable.PendingCount() > 0 {
		bundle, err := p.reliable.Bundle()
		if err != nil {
			t.Fatal(err)
		}
		entries, err := protocol.DecodeReliable(bundle)
		if err != nil {
			t.Fatal(err)
		}
		p.reliable.OnAck(entries[len(entries)-1].Sequence)
	}
	p.addresses = map[string]*net.UDPAddr{"receiver": address}
	if err := s.sendQuantizedSnapshots(ids, time.Now()); err != nil {
		t.Fatal(err)
	}
	seen := map[byte]bool{}
	pages := 0
	for len(seen) < 100 {
		snapshot := readDeltaPacket(t, receiver, p)
		if int(snapshot.Page) != pages || snapshot.Tick != 2 || len(snapshot.Players) == 0 {
			t.Fatal("unexpected snapshot page", snapshot.Page)
		}
		for _, r := range snapshot.Players {
			if seen[r.Slot] {
				t.Fatal("duplicate player", r.Slot)
			}
			seen[r.Slot] = true
		}
		pages++
	}
	if pages < 2 || pages > protocol.SnapshotMaxPages {
		t.Fatal("unexpected page count", pages)
	}
	t.Logf("%d unique players across %d UDP datagrams", len(seen), pages)
}

func TestBattleRoyaleRespectsCustomInterestAndRestoresDefault(t *testing.T) {
	s := prepareModeTestWorker(t, battleRoyale)
	if s.activeInterest.MaxOthers != 99 {
		t.Fatal("default BR visibility")
	}
	if !s.handleControl("lobby-reset") || s.activeInterest.MaxOthers != protocol.AOIMaxOthers {
		t.Fatal("mode leaked into idle worker")
	}
	o := DefaultInterestOptions()
	o.MaxOthers = 12
	if err := s.SetInterestOptions(o); err != nil {
		t.Fatal(err)
	}
	if !s.handleControl("lobby-prepare new 100 100 60000 0 0 copper-basin-100 mode=5") || s.activeInterest.MaxOthers != 12 {
		t.Fatal("configured count not applied")
	}
}

func TestFullBattleRoyaleInterestWithSavedLobbyPolicy(t *testing.T) {
	s := prepareModeTestWorker(t, battleRoyale)
	if err := s.SetDeliveryOptions(DeliveryOptions{BattleRoyaleFullInterest: true}); err != nil {
		t.Fatal(err)
	}
	saved := DefaultInterestOptions()
	saved.NearEnter, saved.NearExit, saved.MaxOthers = 50, 80, 32
	encoded, err := json.Marshal(saved)
	if err != nil {
		t.Fatal(err)
	}
	policy := " aoi=" + base64.RawURLEncoding.EncodeToString(encoded)
	for _, mode := range []matchMode{battleRoyale, 4} {
		cmd := fmt.Sprintf("lobby-prepare p %d %d 60000 0 0 %s mode=%d", mode.capacity(), mode.capacity(), mode.mapID(), mode)
		if !s.handleControl("lobby-reset") || !s.handleControl(cmd+policy) {
			t.Fatal(cmd)
		}
		want := saved
		if mode == battleRoyale {
			want.MaxOthers = 99
		}
		if s.activeInterest != want || s.interest.maxOthers != want.MaxOthers {
			t.Fatalf("mode %v: got %+v", mode, s.activeInterest)
		}
	}
}
