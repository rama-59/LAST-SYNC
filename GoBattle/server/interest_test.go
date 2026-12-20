// 接続先ごとの可視対象選択と優先順位付けを検証するテスト。

package server

import (
	"io"
	"math"
	"testing"

	"hkframework/battle/protocol"
)

// interestFixture は既定の AOI と世代 1 のプレイヤーを人数分用意する。
func interestFixture(count int) (*Server, []uint32) {
	battle := &Server{tick: 1, delivery: DeliveryOptions{AOI: true}, interest: DefaultInterestOptions().limits(),
		sessions: make(map[uint32]*session), players: make(map[uint32]*session), slotByClient: make(map[uint32]byte)}
	ids := make([]uint32, count)
	for index := range ids {
		id := uint32(index + 2)
		ids[index] = id
		peer := &session{id: id, name: "Player", quantized: &quantizedPeer{}, state: protocol.PlayerState{ClientID: id, ObjectID: id + 10, HP: 100, Ammo: 30}}
		peer.motion.Position[0] = float32(index) / 10
		battle.sessions[id], battle.players[id] = peer, peer
		battle.slotByClient[id] = byte(index)
		battle.wireSlots[index].definition = protocol.SlotDefinition{Slot: byte(index), Generation: 1, Active: true, ClientID: id, ObjectID: id + 10}
	}
	return battle, ids
}

// Test fixtures may move players between calls, including twice in the same tick.
func (server *Server) selectInterest(peer *session, ids []uint32) {
	server.selectGridInterest(peer, server.buildInterestGrid(ids))
}

// setTestInterest は起動時と同じ経路でテスト用の AOI 設定を適用する。
func setTestInterest(t *testing.T, battle *Server, options InterestOptions) {
	t.Helper()
	if err := battle.SetInterestOptions(options); err != nil {
		t.Fatal(err)
	}
}

// 扇形を無効にするどちらの指定でも、従来の入退場境界と本人枠を維持する。
func TestInterestHysteresisAndSelf(t *testing.T) {
	for _, mode := range []string{"zero angles", "equal radii"} {
		t.Run(mode, func(t *testing.T) {
			battle, ids := interestFixture(2)
			options := DefaultInterestOptions()
			if mode == "zero angles" {
				options.ConeEnterDegrees, options.ConeExitDegrees = 0, 0
			} else {
				options.FarEnter, options.FarExit = options.NearEnter, options.NearExit
			}
			setTestInterest(t, battle, options)
			peer, other := battle.sessions[2], battle.sessions[3]
			peer.state.Yaw = 90 // 正面でも円形の境界で即退出する。
			for _, probe := range []struct {
				distance float32
				visible  bool
			}{
				{90, false}, {60, true}, {65, true}, {70, true}, {70.01, false}, {65, false}, {60.01, false}, {60, true},
			} {
				other.motion.Position[0] = probe.distance
				battle.selectInterest(peer, ids)
				if !peer.quantized.interest.visible[0] {
					t.Fatal("self omitted")
				}
				if peer.quantized.interest.visible[1] != probe.visible {
					t.Fatal("hysteresis boundary", probe.distance)
				}
				battle.tick += 3
			}
		})
	}
}

// 向きを変えると正面 90m の対象が切り替わり、近距離の対象は常に残る。
func TestInterestForwardConeUsesObserverYaw(t *testing.T) {
	battle, ids := interestFixture(5)
	peer := battle.sessions[ids[0]]
	peer.motion.Position = [3]float32{20, 4, -10}
	positions := [][3]float32{{20, 4, 80}, {20, 4, -100}, {110, 4, -10}, {-25, 4, -10}}
	for i, position := range positions {
		battle.sessions[ids[i+1]].motion.Position = position
	}
	for _, probe := range []struct {
		yaw     float32
		visible [4]bool
	}{
		{0, [4]bool{true, false, false, true}},
		{90, [4]bool{false, false, true, true}},
		{-180, [4]bool{false, true, false, true}},
	} {
		peer.state.Yaw = probe.yaw
		battle.tick += battle.interest.lingerTicks + 1
		battle.selectInterest(peer, ids)
		for i, want := range probe.visible {
			if got := peer.quantized.interest.visible[i+1]; got != want {
				t.Errorf("yaw %v, slot %d: visible %v, want %v", probe.yaw, i+1, got, want)
			}
		}
	}
}

// 扇形の左右の角度境界と遠距離の境界に、入場・退出それぞれの閾値を使う。
func TestInterestConeHysteresis(t *testing.T) {
	battle, ids := interestFixture(2)
	options := DefaultInterestOptions()
	options.FarEnter, options.FarExit = 100, 110
	options.LingerTicks = 0
	setTestInterest(t, battle, options)
	peer, target := battle.sessions[ids[0]], battle.sessions[ids[1]]
	for _, probe := range []struct {
		distance, yaw float32
		visible       bool
	}{
		{100, 60, true}, {110, 75, true}, {110.01, 75, false},
		{105, 0, false}, {100.01, 0, false}, {100, 60.01, false},
		{100, -60, true}, {110, -75, true}, {110, -75.01, false}, {90, -70, false}, {90, 0, true},
	} {
		target.motion.Position = [3]float32{0, 0, probe.distance}
		peer.state.Yaw = probe.yaw
		battle.selectInterest(peer, ids)
		if got := peer.quantized.interest.visible[1]; got != probe.visible {
			t.Fatalf("distance %v, yaw %v: visible %v, want %v", probe.distance, probe.yaw, got, probe.visible)
		}
		battle.tick += 3
	}
}

// 半径には高低差を含め、扇形の角度はピッチによらず水平面で判定する。
func TestInterestConfigurableRadiiAndHorizontalAngle(t *testing.T) {
	for _, probe := range []struct {
		angle, yaw float64
		position   [3]float32
		visible    bool
	}{
		{10, 180, [3]float32{0, 0, 10}, true}, // 扇形の背後でも近距離は全方位。
		{10, 180, [3]float32{0, 0, 11}, false},
		{10, 0, [3]float32{0, 30, 40}, true},   // 距離は 50m、水平角は 0 度。
		{10, 0, [3]float32{0, 31, 40}, false},  // 高低差も半径に含む。
		{10, 0, [3]float32{0, 40, 0}, false},   // 真上には水平方向がない。
		{180, 0, [3]float32{50, 0, 0}, true},   // 半角 90 度の境界。
		{240, 120, [3]float32{0, 0, 50}, true}, // 半角が鈍角でも内積の符号を失わない。
		{240, 121, [3]float32{0, 0, 50}, false},
		{360, 0, [3]float32{0, 0, -50}, true},
		{360, 0, [3]float32{0, 40, 0}, true},
	} {
		battle, ids := interestFixture(2)
		options := DefaultInterestOptions()
		options.NearEnter, options.NearExit, options.FarEnter, options.FarExit = 10, 20, 50, 55
		options.ConeEnterDegrees, options.ConeExitDegrees = probe.angle, probe.angle
		setTestInterest(t, battle, options)
		peer := battle.sessions[ids[0]]
		peer.state.Yaw, peer.state.Pitch = float32(probe.yaw), 80
		battle.sessions[ids[1]].motion.Position = probe.position
		battle.selectInterest(peer, ids)
		if got := peer.quantized.interest.visible[1]; got != probe.visible {
			t.Errorf("angle %v, yaw %v, position %v: visible %v, want %v", probe.angle, probe.yaw, probe.position, got, probe.visible)
		}
	}
}

// 回転中に保持を更新し、背を向けたまま最後の範囲内 Tick から期限を超えたら退出する。
func TestInterestLingerAcrossTurnsAndExpiry(t *testing.T) {
	battle, ids := interestFixture(2)
	peer := battle.sessions[ids[0]]
	battle.sessions[ids[1]].motion.Position = [3]float32{0, 0, 90}
	// スナップショット間隔で三周し、最後に正面を向く。途中で uint32 の Tick も周回させる。
	start := uint32(math.MaxUint32 - 30)
	for elapsed := uint32(0); elapsed <= 180; elapsed += 3 {
		battle.tick = start + elapsed
		peer.state.Yaw = float32(elapsed * 6 % 360)
		battle.selectInterest(peer, ids)
		if !peer.quantized.interest.visible[1] || peer.quantized.interest.changed[1] != start-1 {
			t.Fatalf("visibility changed during rotation at offset %d", elapsed)
		}
	}
	peer.state.Yaw = 180
	lastFacing := battle.tick
	for _, elapsed := range []uint32{3, 30, 119, 120, 121, 150} {
		battle.tick = lastFacing + elapsed
		battle.selectInterest(peer, ids)
		if got, want := peer.quantized.interest.visible[1], elapsed <= 120; got != want {
			t.Fatalf("%d ticks since last in range: visible %v, want %v", elapsed, got, want)
		}
	}
}

// 指定できる最大の保持時間でも、Tick が一周した後に期限切れになる。
func TestInterestMaximumLingerExpiresAfterTickWrap(t *testing.T) {
	battle, ids := interestFixture(2)
	options := DefaultInterestOptions()
	options.LingerTicks = math.MaxUint32
	setTestInterest(t, battle, options)
	peer := battle.sessions[ids[0]]
	battle.sessions[ids[1]].motion.Position = [3]float32{0, 0, 90}
	battle.selectInterest(peer, ids)
	peer.state.Yaw = 180
	battle.tick += math.MaxUint32
	battle.selectInterest(peer, ids)
	if !peer.quantized.interest.visible[1] {
		t.Fatal("maximum linger expired at its inclusive boundary")
	}
	battle.tick++
	battle.selectInterest(peer, ids)
	if peer.quantized.interest.visible[1] {
		t.Fatal("wrapped tick extended an expired linger")
	}
}

// 範囲外で保持していたスロットの新しい世代には、改めて入場条件を適用する。
func TestInterestLingerDoesNotCarryToNewGeneration(t *testing.T) {
	battle, ids := interestFixture(2)
	battle.tick = 42
	peer := battle.sessions[ids[0]]
	battle.sessions[ids[1]].motion.Position = [3]float32{0, 0, 90}
	battle.selectInterest(peer, ids)
	peer.state.Yaw = 180
	battle.tick += 3
	battle.selectInterest(peer, ids)
	if !peer.quantized.interest.visible[1] {
		t.Fatal("old occupant did not linger")
	}
	battle.wireSlots[1].definition.Generation++
	battle.tick += 3
	battle.selectInterest(peer, ids)
	if peer.quantized.interest.visible[1] || peer.quantized.interest.lastInRange[1] != 0 {
		t.Fatal("new occupant inherited old occupant's linger")
	}
}

// 枠が一つのとき、範囲内の保護と範囲外での譲渡を続けて確認する。
func TestInterestLingerYieldsToInRangeCandidate(t *testing.T) {
	battle, ids := interestFixture(3)
	options := DefaultInterestOptions()
	options.MaxOthers = 1
	setTestInterest(t, battle, options)
	peer, retained, newcomer := battle.sessions[ids[0]], battle.sessions[ids[1]], battle.sessions[ids[2]]
	retained.motion.Position[0], newcomer.motion.Position[0] = 50, 200
	battle.selectInterest(peer, ids)
	// 範囲内では最短滞在と定義 ACK 待ちがそれぞれ、より近い新規候補に対して有効。
	newcomer.motion.Position[0] = 1
	peer.quantized.ready[1] = 1
	for _, tick := range []uint32{2, protocol.AOIMinResidenceTicks + 1} {
		battle.tick = tick
		if tick > 2 {
			peer.quantized.ready[1] = 0
		}
		battle.selectInterest(peer, ids)
		if !peer.quantized.interest.visible[1] || peer.quantized.interest.visible[2] {
			t.Fatal("in-range residence or definition protection lost", tick)
		}
	}
	// 範囲外に出た途端、ACK 待ちでも前方 99m の候補に唯一の枠を譲る。
	retained.motion.Position = [3]float32{0, 0, -71}
	newcomer.motion.Position = [3]float32{0, 0, 99}
	battle.tick++
	battle.selectInterest(peer, ids)
	if got := peer.quantized.interest.order; len(got) != 2 || got[0] != 0 || got[1] != 2 {
		t.Fatal("lingering peer kept the only slot", got)
	}
	// 新規候補が切断して枠が空いても、一度退場した相手には再び入場条件を要求する。
	battle.tick++
	battle.selectInterest(peer, ids[:2])
	if len(peer.quantized.interest.order) != 1 {
		t.Fatal("evicted peer reappeared outside entry range")
	}
}

// 起動フラグの不正値を拒否し、適用済みの選択条件を維持する。
func TestInterestOptionsValidation(t *testing.T) {
	battle, _ := interestFixture(1)
	defaults := DefaultInterestOptions()
	for _, invalid := range []struct {
		name   string
		change func(*InterestOptions)
	}{
		{"negative radius", func(o *InterestOptions) { o.NearEnter = -1 }},
		{"NaN radius", func(o *InterestOptions) { o.FarEnter = math.NaN() }},
		{"infinite radius", func(o *InterestOptions) { o.FarExit = math.Inf(1) }},
		{"near enter exceeds exit", func(o *InterestOptions) { o.NearEnter = 71 }},
		{"far enter exceeds exit", func(o *InterestOptions) { o.FarExit = 99 }},
		{"far entry inside near", func(o *InterestOptions) { o.FarEnter = 59 }},
		{"far exit inside near", func(o *InterestOptions) { o.FarEnter, o.FarExit = 60, 69 }},
		{"negative angle", func(o *InterestOptions) { o.ConeEnterDegrees = -1 }},
		{"single zero angle", func(o *InterestOptions) { o.ConeEnterDegrees = 0 }},
		{"unordered angles", func(o *InterestOptions) { o.ConeExitDegrees = 119 }},
		{"over 360 degrees", func(o *InterestOptions) { o.ConeExitDegrees = 361 }},
		{"NaN angle", func(o *InterestOptions) { o.ConeEnterDegrees = math.NaN() }},
		{"negative linger", func(o *InterestOptions) { o.LingerTicks = -1 }},
		{"linger overflow", func(o *InterestOptions) { o.LingerTicks = int64(math.MaxUint32) + 1 }},
		{"zero cap", func(o *InterestOptions) { o.MaxOthers = 0 }},
		{"cap over wire limit", func(o *InterestOptions) { o.MaxOthers = protocol.AOIMaxOthers + 1 }},
	} {
		t.Run(invalid.name, func(t *testing.T) {
			options := defaults
			invalid.change(&options)
			if err := battle.SetInterestOptions(options); err == nil {
				t.Fatalf("accepted invalid options: %+v", options)
			}
			if battle.interest != defaults.limits() {
				t.Fatal("invalid options changed active interest limits")
			}
		})
	}
}

func TestInterestCapDistanceAndAccumulatedPriority(t *testing.T) {
	battle, ids := interestFixture(100)
	peer := battle.sessions[2]
	battle.sessions[101].motion.Position[0] = 59
	battle.selectInterest(peer, ids)
	if len(peer.quantized.interest.order) != 33 {
		t.Fatal("32 others plus self required")
	}
	if peer.quantized.interest.visible[99] {
		t.Fatal("distant candidate selected ahead of closer peers")
	}
	for index := range peer.quantized.ready {
		peer.quantized.ready[index] = 1
	}
	peer.quantized.interest.age[99] = 1000
	battle.tick += protocol.AOIMinResidenceTicks + 1
	battle.selectInterest(peer, ids)
	if !peer.quantized.interest.visible[99] {
		t.Fatal("unsent age did not overcome distance priority")
	}
	if len(peer.quantized.interest.order) != 33 {
		t.Fatal("priority bypassed visible cap")
	}
}

func TestInterestNewGenerationUsesEntryRadius(t *testing.T) {
	battle, ids := interestFixture(2)
	peer := battle.sessions[2]
	battle.selectInterest(peer, ids)
	battle.sessions[3].motion.Position[0] = 65
	battle.tick += 3
	battle.selectInterest(peer, ids)
	if !peer.quantized.interest.visible[1] {
		t.Fatal("existing occupant lost hysteresis")
	}
	battle.wireSlots[1].definition.Generation++
	battle.tick += 3
	battle.selectInterest(peer, ids)
	if peer.quantized.interest.visible[1] {
		t.Fatal("new occupant inherited 70m radius")
	}
}

func TestInterestFirstAndRewoundShotSurviveDefinitionWait(t *testing.T) {
	battle, ids := interestFixture(2)
	shooter := battle.sessions[2]
	shooter.quantized = nil
	shot, err := protocol.EncodeQuantizedTrace(protocol.Trace{ShooterID: 2, ShotID: 1, Tick: 1}, 0, 1)
	if err != nil {
		t.Fatal(err)
	}
	if err = battle.sendTraceEvent(shooter, 0, protocol.QuantizedShotTrace, shot); err != nil {
		t.Fatal(err)
	}
	if shooter.combatEvents == nil {
		t.Fatal("early own shot lost")
	}
	if len(shooter.combatEvents.events) != 1 {
		t.Fatal("early own shot lost")
	}
	shooter.quantized = &quantizedPeer{}
	battle.tick = 15
	battle.selectInterest(shooter, ids)
	shooter.quantized.ready[0] = 1
	events, _, err := battle.readyCombatEvents(shooter)
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 1 {
		t.Fatal("rewound shot incorrectly compared with AOI entry tick")
	}
}

func TestInterestDefinitionsExitReentryAndBackpressure(t *testing.T) {
	battle, ids := interestFixture(2)
	peer := battle.sessions[2]
	for step, distance := range []float32{1, 80, 1} {
		battle.sessions[3].motion.Position[0] = distance
		battle.tick = 10 + uint32(step)*(battle.interest.lingerTicks+1)
		battle.selectInterest(peer, ids)
		if err := battle.queueDefinitions(peer, metricNow()); err != nil {
			t.Fatal(err)
		}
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
			if entry.Type != protocol.EntityDefinitions {
				continue
			}
			definitions, err := protocol.DecodeSlotDefinitions(entry.Payload)
			if err != nil {
				t.Fatal(err)
			}
			for _, definition := range definitions {
				if definition.Slot != 1 {
					continue
				}
				found = true
				if definition.Generation != 1 || !definition.Scoped || definition.EffectiveTick != battle.tick-1 {
					t.Fatal("global generation changed or effective tick missing", definition)
				}
				if definition.Active != (step != 1) {
					t.Fatal("wrong enter/exit notification")
				}
			}
		}
		if !found {
			t.Fatal("visibility change not queued")
		}
		if peer.quantized.ready[1] != 0 {
			t.Fatal("new visibility considered ACKed prematurely")
		}
		peer.reliable.OnAck(entries[len(entries)-1].Sequence)
	}
	// 30件でAOI通知を待機させ、Reliableの32件上限を拡張しない。
	for peer.reliable.PendingCount() < protocol.MaxReliableBacklog-2 {
		if err := peer.reliable.Queue(protocol.Chat, []byte{1}); err != nil {
			t.Fatal(err)
		}
	}
	peer.quantized.sent[1] = 0
	if err := battle.queueDefinitions(peer, metricNow()); err != nil {
		t.Fatal(err)
	}
	if peer.deliveryFailed || peer.quantized.sent[1] != 0 {
		t.Fatal("definition backlog did not apply backpressure")
	}
}

func TestInterestExitPagesPrecedeEnterPages(t *testing.T) {
	battle, ids := interestFixture(100)
	peer := battle.sessions[2]
	visible := [protocol.MaxWireSlots]bool{}
	drain := func() {
		t.Helper()
		for peer.reliable.PendingCount() > 0 {
			payload, err := peer.reliable.BundleLimit(protocol.MaxEventDatagram - protocol.HeaderSize)
			if err != nil {
				t.Fatal(err)
			}
			entries, err := protocol.DecodeReliable(payload)
			if err != nil {
				t.Fatal(err)
			}
			for _, entry := range entries {
				if entry.Type != protocol.EntityDefinitions {
					continue
				}
				definitions, err := protocol.DecodeSlotDefinitions(entry.Payload)
				if err != nil {
					t.Fatal(err)
				}
				for _, definition := range definitions {
					visible[definition.Slot] = definition.Active
					count := 0
					for _, active := range visible {
						if active {
							count++
						}
					}
					if count > protocol.AOIMaxOthers+1 {
						t.Fatal("receiver exceeded visible cap between Reliable pages")
					}
				}
			}
			peer.reliable.OnAck(entries[len(entries)-1].Sequence)
		}
	}
	battle.selectInterest(peer, ids)
	if err := battle.queueDefinitions(peer, metricNow()); err != nil {
		t.Fatal(err)
	}
	drain()
	if err := battle.queueDefinitions(peer, metricNow()); err != nil {
		t.Fatal(err)
	}
	for index := 33; index <= 64; index++ {
		peer.quantized.interest.age[index] = 1000
	}
	battle.tick = 61
	battle.selectInterest(peer, ids)
	if err := battle.queueDefinitions(peer, metricNow()); err != nil {
		t.Fatal(err)
	}
	drain()
	if visible[1] {
		t.Fatal("old candidate was not removed")
	}
	if !visible[64] {
		t.Fatal("new candidate was not introduced")
	}
}

func TestDisconnectReleasesInterestMetrics(t *testing.T) {
	battle, _ := interestFixture(2)
	if err := battle.EnableMetrics(io.Discard, 0); err != nil {
		t.Fatal(err)
	}
	battle.metrics.interestUnique = map[uint32]int{2: 2, 3: 2}
	battle.remove(battle.sessions[2])
	if _, exists := battle.metrics.interestUnique[2]; exists {
		t.Fatal("disconnected client's interest metrics retained")
	}
	if battle.metrics.interestUnique[3] != 2 {
		t.Fatal("another client's metrics removed")
	}
}

func TestNeverVisibleScoreRetiresOnDisconnect(t *testing.T) {
	battle, ids := interestFixture(2)
	peer := battle.sessions[2]
	other := battle.sessions[3]
	other.motion.Position[0] = 1000
	battle.selectInterest(peer, ids)
	if err := battle.queueDefinitions(peer, metricNow()); err != nil {
		t.Fatal(err)
	}
	slot := battle.slotByClient[3]
	if !peer.quantized.hasMeta[slot] || peer.quantized.interest.advertised[slot] {
		t.Fatal("fixture must know score without visibility")
	}
	bundle, _ := peer.reliable.Bundle()
	entries, _ := protocol.DecodeReliable(bundle)
	for _, entry := range entries {
		peer.reliable.OnAck(entry.Sequence)
	}
	battle.remove(other)
	battle.tick++
	if err := battle.ensureWireSlots(); err != nil {
		t.Fatal(err)
	}
	battle.selectInterest(peer, []uint32{2})
	if err := battle.queueDefinitions(peer, metricNow()); err != nil {
		t.Fatal(err)
	}
	bundle, _ = peer.reliable.Bundle()
	entries, _ = protocol.DecodeReliable(bundle)
	retired := 0
	for _, entry := range entries {
		if entry.Type == protocol.EntityDefinitions {
			definitions, err := protocol.DecodeSlotDefinitions(entry.Payload)
			if err != nil {
				t.Fatal(err)
			}
			for _, definition := range definitions {
				if definition.Slot == slot {
					if definition.Active || definition.Generation <= peer.quantized.meta[slot].Generation {
						t.Fatal("invalid retirement")
					}
					retired++
				}
			}
		}
		peer.reliable.OnAck(entry.Sequence)
	}
	if retired != 1 {
		t.Fatal("missing global score retirement", retired)
	}
	if err := battle.queueDefinitions(peer, metricNow()); err != nil {
		t.Fatal(err)
	}
	if peer.reliable.PendingCount() != 0 {
		t.Fatal("retirement repeated")
	}
}
