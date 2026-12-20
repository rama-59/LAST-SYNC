package loadbot

import (
	"encoding/binary"
	"math"
	"math/rand"
	"testing"
	"time"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// 静止した標的に対する入力の射線を、本番と同じ体寸法・プレイヤー判定で集計する。
func TestMatchBotShotAccuracy(t *testing.T) {
	body := simulation.DefaultBody()
	for _, tc := range []struct {
		mode             byte
		position         simulation.Vec3
		minHits, maxHits int
	}{
		{1, simulation.Vec3{0, 0, 3}, 340, 460},
		{1, simulation.Vec3{10, 0, 10}, 340, 460},
		{1, simulation.Vec3{0, 2, 65}, 340, 460},
		{battleRoyaleMode, simulation.Vec3{0, 0, 3}, 70, 130},
		{battleRoyaleMode, simulation.Vec3{10, 0, 10}, 70, 130},
		{battleRoyaleMode, simulation.Vec3{0, 2, 36}, 70, 130},
	} {
		position := tc.position
		b := bot{config: Config{Terrain: &PlayMap{field: simulation.BuildField(simulation.MapData{}, body), step: 1}},
			random: rand.New(rand.NewSource(37)), result: BotResult{ClientID: 2}}
		b.play.started = true
		b.play.view = matchView{mode: tc.mode, enemies: [4]uint32{3}, radius: 410}
		b.play.own = protocol.OwnState{HP: 100, Ammo: 30}
		b.publicKnown[0] = true
		b.definitions[0] = protocol.SlotDefinition{Active: true, ClientID: 3}
		b.publicStates[0].Alive = true
		var history simulation.History
		history.Record(3, simulation.Sample{Tick: 1, Position: position, Alive: true})
		for axis, v := range position {
			b.publicStates[0].Position[axis] = int32(math.Round(float64(v) / protocol.PositionStepPublic))
		}
		hits, shots := 0, 0
		now := time.Unix(100, 0)
		start, previous := now, time.Time{}
		for frame := 0; frame < 180000 && shots < 2000; frame++ {
			now = now.Add(commandInterval)
			b.lastSnapshot = now
			if b.playInput(now)&protocol.ButtonFire == 0 {
				continue
			}
			shots++
			if tc.mode == battleRoyaleMode && (now.Sub(start) < brOpeningDelay || now.Sub(previous) < 750*time.Millisecond) {
				t.Fatal("battle royale bot fired too early")
			}
			previous = now
			yaw, pitch := float64(b.yaw)*math.Pi/180, float64(b.pitch)*math.Pi/180
			s, c := math.Sincos(yaw)
			origin := simulation.Vec3{float32(s) * .75, body.HalfHeight * .5, float32(c) * .75}
			direction := simulation.Vec3{float32(s * math.Cos(pitch)), float32(math.Sin(pitch)), float32(c * math.Cos(pitch))}
			if simulation.RaycastPlayers(origin, direction, 100, &history, 1, 2, body).Found {
				hits++
			}
		}
		t.Logf("mode %d target %v: %d/%d hits", tc.mode, position, hits, shots)
		if shots != 2000 || hits < tc.minHits || hits > tc.maxHits {
			t.Fatalf("unexpected hit rate or firing cadence at %v", position)
		}
	}
}

// 同じ直線上の味方・敵・未登録者を識別し、反応時間を経て敵へ撃ち始める。
func TestMatchBotTeamCombat(t *testing.T) {
	now := time.Unix(100, 0)
	b := bot{
		config:       Config{PlayMatch: true, Terrain: &PlayMap{field: simulation.BuildField(simulation.MapData{}, simulation.DefaultBody())}},
		deltaHistory: &snapshots.History{StreamID: 5}, result: BotResult{ClientID: 2},
		random: rand.New(rand.NewSource(4)), lastSnapshot: now, tick: 100,
	}
	b.updatePlayPosition(protocol.DeltaSnapshotData{Flags: 1, Own: protocol.OwnState{HP: 100, Ammo: 30}})
	data := make([]byte, 26+3*9)
	binary.BigEndian.PutUint64(data, 5)
	binary.BigEndian.PutUint32(data[8:], 100)
	data[12], data[13], data[21] = 2, 1, 3
	for i, team := range []byte{1, 1, 2} {
		row := data[22+9*i:]
		binary.BigEndian.PutUint32(row, uint32(i+2))
		row[4] = team
	}
	b.readPlayStatus(data)
	for slot, id := range []uint32{3, 4, 7} {
		b.definitions[slot] = protocol.SlotDefinition{Active: true, ClientID: id}
		b.publicKnown[slot], b.publicTicks[slot] = true, 100
		b.publicStates[slot] = protocol.PublicState{Alive: true, Position: [3]int32{0, 0, int32(100 * (slot + 1))}}
	}
	fires := 0
	for frame := 0; frame < 55; frame++ {
		buttons := b.playInput(now.Add(time.Duration(frame) * commandInterval))
		if b.play.target != 4 {
			t.Fatalf("selected target %d", b.play.target)
		}
		if buttons&protocol.ButtonFire != 0 {
			if frame < 12 {
				t.Fatal("fired before reaction time")
			}
			fires++
		}
	}
	if fires == 0 {
		t.Fatal("never fired at opponent")
	}
	b.play.own.Ammo = 0
	if b.playInput(now.Add(55*commandInterval)) != protocol.ButtonReload {
		t.Fatal("empty magazine")
	}
	b.play.own.HP = 0
	if b.playInput(now.Add(56*commandInterval)) != 0 || b.move != ([3]float32{}) {
		t.Fatal("dead bot acted")
	}
}

// リングの符号付き座標・縮小を復元し、古い時刻や別の試合の通知で巻き戻さない。
func TestMatchBotRingStatus(t *testing.T) {
	b := bot{deltaHistory: &snapshots.History{StreamID: 12}}
	data := make([]byte, 38)
	binary.BigEndian.PutUint64(data, 12)
	binary.BigEndian.PutUint32(data[8:], 30)
	data[12] = 5
	binary.BigEndian.PutUint16(data[19:], 250)
	binary.BigEndian.PutUint16(data[22:], 0xff38)
	binary.BigEndian.PutUint16(data[26:], 150)
	b.readPlayStatus(data)
	want := b.play.view
	if want.radius != 25 || want.center != (simulation.Vec3{-20, 0, 15}) {
		t.Fatal(want)
	}
	binary.BigEndian.PutUint32(data[8:], 29)
	binary.BigEndian.PutUint16(data[19:], 300)
	b.readPlayStatus(data)
	binary.BigEndian.PutUint32(data[8:], 31)
	binary.BigEndian.PutUint64(data, 13)
	b.readPlayStatus(data)
	if b.play.view != want {
		t.Fatal("accepted stale or foreign ring")
	}
}
