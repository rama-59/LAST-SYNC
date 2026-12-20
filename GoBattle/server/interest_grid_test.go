package server

import (
	"math"
	"math/rand"
	"net"
	"testing"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
)

// Compare the sparse query to the exact per-player predicate, including obtuse
// cones, negative cell coordinates, boundary crossings and high slot numbers.
func TestInterestGridMatchesDirectSelection(t *testing.T) {
	battle, ids := interestFixture(100)
	rng := rand.New(rand.NewSource(17))
	for _, unlimited := range []bool{false, true} {
		for _, angle := range []float64{0, 5, 120, 180, 290, 360} {
			options := DefaultInterestOptions()
			options.ConeEnterDegrees, options.ConeExitDegrees = angle, angle
			if !unlimited {
				options.FarEnter, options.FarExit = 700, 800
			}
			battle.interest = options.limits()
			battle.interest.maxOthers = len(ids) - 1
			for step := range 16 {
				peer := battle.sessions[ids[0]]
				peer.quantized = &quantizedPeer{}
				peer.state.Yaw = float32(step)*22.5 + float32(rng.Float64()*22.5-11.25)
				for _, id := range ids {
					battle.sessions[id].motion.Position = [3]float32{float32(rng.Intn(2400) - 1200), float32(rng.Intn(100)), float32(rng.Intn(2400) - 1200)}
				}
				grid := battle.buildInterestGrid(ids)
				battle.selectGridInterest(peer, grid)
				fx, fz := math.Sincos(float64(peer.state.Yaw) * math.Pi / 180)
				for _, id := range ids[1:] {
					p, o := battle.sessions[id].motion.Position, peer.motion.Position
					x, y, z := float64(p[0]-o[0]), float64(p[1]-o[1]), float64(p[2]-o[2])
					want := battle.interest.enter.contains(x*x+y*y+z*z, x*x+z*z, x*fx+z*fz)
					if peer.quantized.interest.visible[battle.slotByClient[id]] != want {
						t.Fatalf("unlimited=%v angle=%v yaw=%v position=%v origin=%v", unlimited, angle, peer.state.Yaw, p, o)
					}
				}
			}
		}
	}
}

func TestInterestGridSharesCandidatesNotFinalVisibility(t *testing.T) {
	battle, ids := interestFixture(3)
	options := DefaultInterestOptions()
	options.ConeEnterDegrees, options.ConeExitDegrees = 20, 20
	options.LingerTicks = 0
	setTestInterest(t, battle, options)
	a, b, target := battle.sessions[ids[0]], battle.sessions[ids[1]], battle.sessions[ids[2]]
	a.motion.Position = [3]float32{1, 0, 1}
	b.motion.Position = [3]float32{31, 0, 31}
	a.state.Yaw, b.state.Yaw = -10, 10
	target.motion.Position = [3]float32{2110, 0, 8000}
	grid := battle.buildInterestGrid(ids)
	battle.selectGridInterest(a, grid)
	battle.selectGridInterest(b, grid)
	if len(grid.views) != 1 || a.quantized.interest.visible[2] || !b.quantized.interest.visible[2] {
		t.Fatal("shared cell/heading must still respect each observer's exact cone")
	}
	battle.tick += 3
	target.motion.Position[0] *= -1
	grid = battle.buildInterestGrid(ids)
	battle.selectGridInterest(a, grid)
	battle.selectGridInterest(b, grid)
	if !a.quantized.interest.visible[2] || b.quantized.interest.visible[2] {
		t.Fatal("moved target retained its old cell or cached visibility")
	}
}

// Drive the production selection, packing and batch-completion paths, then
// decode the actual outbound payload for each connection without using sockets.
func TestInterestDistanceCadenceOnWire(t *testing.T) {
	battle, ids := interestFixture(5)
	depths := []float32{0, 30, 100, 300, 8000}
	for i, id := range ids {
		battle.sessions[id].motion.Position = [3]float32{0, 0, depths[i]}
	}
	battle.tick = math.MaxUint32 - 14
	grid := battle.buildInterestGrid(ids)
	var definitions [5][protocol.MaxWireSlots]protocol.SlotDefinition
	var histories [5]snapshots.History
	for _, id := range ids {
		peer := battle.sessions[id]
		battle.selectGridInterest(peer, grid)
		if err := battle.queueDefinitions(peer, metricNow()); err != nil {
			t.Fatal(err)
		}
		for peer.reliable.PendingCount() > 0 {
			bundle, err := peer.reliable.Bundle()
			if err != nil {
				t.Fatal(err)
			}
			entries, err := protocol.DecodeReliable(bundle)
			if err != nil {
				t.Fatal(err)
			}
			for _, entry := range entries {
				if entry.Type == protocol.EntityDefinitions {
					page, err := protocol.DecodeSlotDefinitions(entry.Payload)
					if err != nil {
						t.Fatal(err)
					}
					for _, definition := range page {
						definitions[battle.slotByClient[id]][definition.Slot] = definition
					}
				}
				peer.reliable.OnAck(entry.Sequence)
			}
		}
		peer.addresses = map[string]*net.UDPAddr{"capture": {}}
	}
	battle.inDeliveryTick = true
	var received [5][5]int
	farDeltas := 0
	battle.batchWriter = func(packets []outboundDatagram) (int, error) {
		for _, packet := range packets {
			data, err := protocol.DecodePacket(packet.data)
			if err != nil || data.Type != protocol.QuantizedSnapshot {
				t.Fatalf("snapshot: %v %v", data.Type, err)
			}
			snapshot, err := protocol.DecodeDeltaSnapshot(data.Payload)
			if err != nil {
				t.Fatal(err)
			}
			viewer := battle.slotByClient[packet.id]
			if snapshot.Own.Slot != viewer || snapshot.Tick != battle.tick-1 {
				t.Fatal("incorrect observer/tick")
			}
			history := &histories[viewer]
			if history.StreamID == 0 {
				history.StreamID = snapshot.StreamID
			}
			if _, err := history.Restore(snapshot, &definitions[viewer], snapshotNowNS()); err != nil {
				t.Fatalf("viewer %d tick %d: %v", viewer, snapshot.Tick, err)
			}
			for _, record := range snapshot.Players {
				received[viewer][record.Slot]++
				if viewer == 0 && record.Slot == 4 && !record.Absolute {
					farDeltas++
				}
			}
		}
		return len(packets), nil
	}
	send := func() {
		t.Helper()
		if err := battle.sendQuantizedSnapshots(ids, metricNow()); err != nil {
			t.Fatal(err)
		}
		if err := battle.flushDatagrams(); err != nil {
			t.Fatal(err)
		}
		for i, id := range ids {
			history := &histories[i]
			battle.acknowledgeSnapshots(battle.sessions[id], protocol.SnapshotAck{StreamID: history.StreamID, Receipts: history.Receipts()})
		}
		battle.tick += 3
	}
	for range 20 {
		send()
	}
	if received[0] != [5]int{20, 20, 10, 5, 2} {
		t.Fatalf("one second, 0/30/100/300/8000 m: %v", received[0])
	}
	if farDeltas == 0 {
		t.Fatal("far target never reused its acknowledged baseline")
	}
	if received[4][0] != 0 || received[4][4] != 20 {
		t.Fatalf("distant observer looking away: %v", received[4])
	}
	if !battle.sessions[ids[0]].quantized.interest.visible[4] {
		t.Fatal("throttled target exited")
	}
	send() // far state sent; the next snapshot ordinarily skips it
	// Moving a viewer may enqueue new reliable definitions; only capture viewer zero below.
	for _, id := range ids[1:] {
		battle.sessions[id].addresses = nil
	}
	battle.sessions[ids[4]].motion.Position[2] = 10
	before := received[0][4]
	send()
	if received[0][4] != before+1 {
		t.Fatal("approaching target waited for its old distant deadline")
	}
}
