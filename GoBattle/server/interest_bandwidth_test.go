package server

import (
	"encoding/json"
	"math"
	"math/rand"
	"net"
	"os"
	"testing"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
)

const (
	lodPlayers        = 16
	lodHz             = 20
	lodWarmupSeconds  = 5
	lodMeasureSeconds = 30
)

type lodSample struct {
	Spacing, Seed                int
	LOD                          bool
	Bytes, Packets, OtherUpdates int
}

// TestDistanceLODBandwidth is an opt-in measurement of encoded datagrams.
// Each pair uses exactly the same authoritative states and visible population.
func TestDistanceLODBandwidth(t *testing.T) {
	if os.Getenv("HK_MEASURE_LOD") != "1" {
		t.Skip("set HK_MEASURE_LOD=1 to run bandwidth measurements")
	}
	for _, spacing := range []int{4, 32, 120} {
		for seed := 1; seed <= 3; seed++ {
			before := measureDistanceLOD(t, spacing, seed, false)
			after := measureDistanceLOD(t, spacing, seed, true)
			if before.OtherUpdates != lodPlayers*(lodPlayers-1)*lodHz*lodMeasureSeconds {
				t.Fatalf("unexpected baseline population: %+v", before)
			}
			if before.Packets != after.Packets || before.Packets != lodPlayers*lodHz*lodMeasureSeconds {
				t.Fatalf("unexpected snapshot count: %+v, %+v", before, after)
			}
			if spacing == 4 && (before.Bytes != after.Bytes || before.OtherUpdates != after.OtherUpdates) {
				t.Fatalf("near-only control changed: %+v, %+v", before, after)
			}
			for _, sample := range []lodSample{before, after} {
				row, err := json.Marshal(sample)
				if err != nil {
					t.Fatal(err)
				}
				t.Logf("LOD_SAMPLE %s", row)
			}
		}
	}
}

func measureDistanceLOD(t *testing.T, spacing, seed int, enabled bool) lodSample {
	t.Helper()
	battle, ids := interestFixture(lodPlayers)
	battle.delivery.Split = true
	options := DefaultInterestOptions()
	options.NearEnter, options.NearExit = 1000, 1000
	options.FarEnter, options.FarExit = 1000, 1000
	setTestInterest(t, battle, options)

	random := rand.New(rand.NewSource(int64(seed)))
	var phases [lodPlayers]float64
	for i := range phases {
		phases[i] = random.Float64() * 2 * math.Pi
	}
	move := func(frame int) {
		for i, id := range ids {
			peer := battle.sessions[id]
			angle := float64(frame)/lodHz + phases[i]
			x := (float64(i%4)-1.5)*float64(spacing) + 2*math.Cos(angle)
			z := (float64(i/4)-1.5)*float64(spacing) + 2*math.Sin(angle)
			peer.motion.Position = [3]float32{float32(x), 1, float32(z)}
			peer.motion.Grounded = true
			peer.state.Yaw = float32(math.Atan2(-math.Sin(angle), math.Cos(angle)) * 180 / math.Pi)
		}
	}
	move(0)
	grid := battle.buildInterestGrid(ids)
	var definitions [lodPlayers][protocol.MaxWireSlots]protocol.SlotDefinition
	for i, id := range ids {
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
					for _, d := range page {
						definitions[i][d.Slot] = d
					}
				}
				peer.reliable.OnAck(entry.Sequence)
			}
		}
		peer.addresses = map[string]*net.UDPAddr{"capture": {}}
	}

	sample := lodSample{Spacing: spacing, Seed: seed, LOD: enabled}
	histories := make([]snapshots.History, lodPlayers)
	collect := false
	battle.inDeliveryTick = true
	battle.batchWriter = func(packets []outboundDatagram) (int, error) {
		for _, packet := range packets {
			data, err := protocol.DecodePacket(packet.data)
			if err != nil || data.Type != protocol.QuantizedSnapshot {
				t.Fatalf("unexpected datagram: %v, %v", data.Type, err)
			}
			snapshot, err := protocol.DecodeDeltaSnapshot(data.Payload)
			if err != nil {
				t.Fatal(err)
			}
			viewer := battle.slotByClient[packet.id]
			if snapshot.Own.Slot != viewer || snapshot.Tick != battle.tick-1 {
				t.Fatal("snapshot recipient or tick mismatch")
			}
			history := &histories[viewer]
			if history.StreamID == 0 {
				history.StreamID = snapshot.StreamID
			}
			if _, err := history.Restore(snapshot, &definitions[viewer], snapshotNowNS()); err != nil {
				t.Fatal(err)
			}
			if collect {
				sample.Bytes += len(packet.data)
				sample.Packets++
				for _, record := range snapshot.Players {
					if record.Slot != viewer {
						sample.OtherUpdates++
					}
				}
			}
		}
		return len(packets), nil
	}
	for frame := 0; frame < (lodWarmupSeconds+lodMeasureSeconds)*lodHz; frame++ {
		collect = frame >= lodWarmupSeconds*lodHz
		move(frame)
		if !enabled {
			// Expire only the cadence deadline. The normal sender still selects,
			// packs, records, and acknowledges every snapshot and delta baseline.
			for _, id := range ids {
				state := &battle.sessions[id].quantized.interest
				for i := range ids {
					state.lastSent[i] = battle.tick - 1 - protocol.TicksPerSecond
				}
			}
		}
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
		battle.tick += protocol.TicksPerSecond / lodHz
	}
	return sample
}
