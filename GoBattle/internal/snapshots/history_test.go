// スナップショットの履歴保持、基準検索と受信確認を検証するテスト。

package snapshots

import (
	"errors"
	"math"
	"testing"
	"unsafe"

	"hkframework/battle/protocol"
)

// definitionsForTest は各ケースで共通の世代と可視開始Tickを持つ定義を用意する。
func definitionsForTest(slots ...byte) [protocol.MaxWireSlots]protocol.SlotDefinition {
	var definitions [protocol.MaxWireSlots]protocol.SlotDefinition
	for _, slot := range slots {
		definitions[slot] = protocol.SlotDefinition{Slot: slot, Active: true, Generation: 1, Scoped: true, EffectiveTick: 90}
	}
	return definitions
}

func fullForTest(slot byte, state protocol.PublicState) protocol.DeltaPublicRecord {
	return protocol.DeltaPublicRecord{Slot: slot, Generation: 1, Absolute: true, Mask: protocol.DeltaPositionMask | protocol.DeltaPoseMask, State: state}
}

func snapshotForTest(tick uint32, page byte, records ...protocol.DeltaPublicRecord) protocol.DeltaSnapshotData {
	return protocol.DeltaSnapshotData{Tick: tick, StreamID: 7, Page: page, Own: protocol.OwnState{Generation: 1}, Players: records}
}

func requireState(t *testing.T, history *History, tick uint32, slot byte, generation, visibility uint32, want protocol.PublicState) {
	t.Helper()
	got, found := history.Lookup(tick, slot, generation, visibility)
	if !found {
		t.Fatalf("missing state tick=%d slot=%d", tick, slot)
	}
	if got != want {
		t.Fatalf("tick=%d slot=%d: got %+v want %+v", tick, slot, got, want)
	}
}

func requireRestore(t *testing.T, history *History, snapshot protocol.DeltaSnapshotData, definitions *[protocol.MaxWireSlots]protocol.SlotDefinition) *Frame {
	t.Helper()
	frame, err := history.Restore(snapshot, definitions, int64(snapshot.Tick)*1000000)
	if err != nil {
		t.Fatal(err)
	}
	return frame
}

func TestHistoryBoundedAndChronologicalAcrossWrap(t *testing.T) {
	history := History{StreamID: 7}
	oldest := uint32(math.MaxUint32 - 45)
	// 到着が逆順でも最古tickを追い出す。受信順のLRUにはしない。
	for index := protocol.SnapshotHistoryLength - 1; index >= 0; index-- {
		tick := oldest + uint32(index*3)
		frame := history.Put(tick, 0, int64(index))
		if frame == nil {
			t.Fatal("in-window frame rejected", tick)
		}
		frame.SentMask = 1
		frame.Entries[0] = Entry{Generation: 1, Flags: 1, State: protocol.PublicState{Position: [3]int32{int32(index)}}}
	}
	if history.Count != protocol.SnapshotHistoryLength {
		t.Fatal("history count is not capacity", history.Count)
	}
	latest := oldest + uint32((protocol.SnapshotHistoryLength-1)*3)
	if history.LatestTick != latest {
		t.Fatalf("latest %d want %d", history.LatestTick, latest)
	}
	if history.Put(oldest-3, 0, 0) != nil {
		t.Fatal("old arrival evicted a newer frame")
	}
	for index := 0; index < 1000; index++ {
		latest += 3
		if history.Put(latest, 0, int64(index)) == nil {
			t.Fatal("new frame rejected")
		}
		if history.Count != protocol.SnapshotHistoryLength {
			t.Fatal("history grew past fixed capacity", history.Count)
		}
	}
	if history.Find(oldest) != nil {
		t.Fatal("evicted frame remains findable")
	}
	if history.Find(latest) == nil {
		t.Fatal("latest frame missing")
	}
	if unsafe.Sizeof(Entry{}) != 32 {
		t.Fatalf("entry size changed: %d", unsafe.Sizeof(Entry{}))
	}
	if unsafe.Sizeof(Frame{}) != 4128 {
		t.Fatalf("frame size changed: %d", unsafe.Sizeof(Frame{}))
	}
	if unsafe.Sizeof(History{}) != 132128 {
		t.Fatalf("history size changed: %d", unsafe.Sizeof(History{}))
	}
	history.Reset(2)
	if history.StreamID != 7 {
		t.Fatal("reset changed connection identity")
	}
	if history.Count != 0 {
		t.Fatal("reset retained history")
	}
	if history.Find(latest) != nil {
		t.Fatal("reset retained frame")
	}
	if len(history.Receipts()) != 0 {
		t.Fatal("reset retained pending acknowledgements")
	}
}

func TestHistoryRejectsAmbiguousHalfWrap(t *testing.T) {
	history := History{StreamID: 7}
	history.Put(100, 0, 0)
	if history.Put(100+(uint32(1)<<31), 0, 0) != nil {
		t.Fatal("ambiguous half-cycle tick accepted")
	}
}

func TestRestoreIndependentPagesAndPartialLoss(t *testing.T) {
	history := History{StreamID: 7}
	definitions := definitionsForTest(0, 1, 2)
	states := []protocol.PublicState{
		{Position: [3]int32{-20000, 100, 7000}, Alive: true},
		{Position: [3]int32{20000, 100, -7000}, Yaw: 200},
		{Position: [3]int32{30000, 300, 30000}, Pitch: 100},
	}
	page1 := snapshotForTest(100, 1, fullForTest(1, states[1]))
	first := requireRestore(t, &history, page1, &definitions)
	if first.SentMask != 2 {
		t.Fatal("unreceived page marked complete")
	}
	if _, found := history.Lookup(100, 0, 1, 90); found {
		t.Fatal("missing page entity invented")
	}
	for _, receipt := range history.Receipts() {
		if receipt.Page != 1 {
			t.Fatal("missing page acknowledged")
		}
	}
	if requireRestore(t, &history, page1, &definitions) != first {
		t.Fatal("duplicate page created a second frame")
	}
	copy1 := protocol.DeltaPublicRecord{Slot: 1, Generation: 1, BaseAge: 3}
	requireRestore(t, &history, snapshotForTest(103, 1, copy1), &definitions)
	requireState(t, &history, 103, 1, 1, 90, states[1])
	copy0 := protocol.DeltaPublicRecord{Slot: 0, Generation: 1, BaseAge: 3}
	_, missingErr := history.Restore(snapshotForTest(103, 0, copy0), &definitions, 0)
	if !errors.Is(missingErr, ErrBaseline) {
		t.Fatal("missing first page was incorrectly treated as baseline", missingErr)
	}
	if history.Find(103).SentMask != 2 {
		t.Fatal("failed delta page marked complete")
	}
	requireRestore(t, &history, snapshotForTest(100, 0, fullForTest(0, states[0])), &definitions)
	if first.SentMask != 3 {
		t.Fatal("same-tick page did not merge")
	}
	if history.Count != 2 {
		t.Fatal("same-tick pages consumed extra frames")
	}
	requireState(t, &history, 100, 0, 1, 90, states[0])
	requireState(t, &history, 100, 1, 1, 90, states[1])
	// 別tickが先に来ても、保持窓内の古いページは復元できる。
	requireRestore(t, &history, snapshotForTest(106, 0, fullForTest(2, states[2])), &definitions)
	requireRestore(t, &history, snapshotForTest(103, 0, fullForTest(0, states[0])), &definitions)
	if history.LatestTick != 106 {
		t.Fatal("late page moved latest tick backwards")
	}
	if _, found := history.Lookup(103, 2, 1, 90); found {
		t.Fatal("unlisted entity carried into a new tick")
	}
	_, err := history.Restore(snapshotForTest(100, 2, fullForTest(0, states[2])), &definitions, 0)
	if !errors.Is(err, protocol.ErrQuantized) {
		t.Fatal("same entity on another page accepted", err)
	}
	if first.SentMask != 3 {
		t.Fatal("invalid page marked complete")
	}
	requireState(t, &history, 100, 0, 1, 90, states[0])
}

func TestRestoreDuplicateRevalidatesCurrentDefinitionAndContent(t *testing.T) {
	state := protocol.PublicState{Position: [3]int32{-10000, 20000, 30000}}
	cases := []struct {
		name   string
		mutate func(*protocol.SlotDefinition, *protocol.DeltaSnapshotData)
		want   error
	}{
		{"inactive", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { d.Active = false }, ErrDefinition},
		{"new generation", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { d.Generation++ }, ErrDefinition},
		{"reentry after page", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { d.EffectiveTick = 101 }, ErrOldPage},
		{"different visibility interval", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { d.EffectiveTick = 95 }, protocol.ErrQuantized},
		{"different state", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { s.Players[0].State.Position[0]++ }, protocol.ErrQuantized},
		{"missing entity", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { s.Players = nil }, protocol.ErrQuantized},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			history := History{StreamID: 7}
			definitions := definitionsForTest(0)
			snapshot := snapshotForTest(100, 0, fullForTest(0, state))
			requireRestore(t, &history, snapshot, &definitions)
			test.mutate(&definitions[0], &snapshot)
			frame, err := history.Restore(snapshot, &definitions, 0)
			if !errors.Is(err, test.want) {
				t.Fatalf("got %v want %v", err, test.want)
			}
			if frame != nil {
				t.Fatal("invalid duplicate returned a frame for display")
			}
			requireState(t, &history, 100, 0, 1, 90, state)
		})
	}
}

func TestRestoreIsAtomicOnMissingBaseline(t *testing.T) {
	history := History{StreamID: 7}
	definitions := definitionsForTest(0, 1)
	base := protocol.PublicState{Position: [3]int32{10000, -10000, 20000}}
	requireRestore(t, &history, snapshotForTest(100, 0, fullForTest(0, base)), &definitions)
	copy0 := protocol.DeltaPublicRecord{Slot: 0, Generation: 1, BaseAge: 3}
	copy1 := protocol.DeltaPublicRecord{Slot: 1, Generation: 1, BaseAge: 3}
	_, err := history.Restore(snapshotForTest(103, 0, copy0, copy1), &definitions, 0)
	if !errors.Is(err, ErrBaseline) {
		t.Fatal("missing entity baseline accepted", err)
	}
	if history.Find(103) != nil {
		t.Fatal("failed page published partial state")
	}
	for _, receipt := range history.Receipts() {
		if receipt.Tick == 103 {
			t.Fatal("unrestored page acknowledged")
		}
	}
	// 足りなかった対象のFullで回復し、その後のCOPY基準として使える。
	requireRestore(t, &history, snapshotForTest(106, 0, fullForTest(1, base)), &definitions)
	copy1.BaseAge = 3
	requireRestore(t, &history, snapshotForTest(109, 0, copy1), &definitions)
	requireState(t, &history, 109, 1, 1, 90, base)
}

func TestRestoreDefinitionVisibilityAndStreamBoundaries(t *testing.T) {
	state := protocol.PublicState{Position: [3]int32{-12345, 333, 20000}}
	cases := []struct {
		name   string
		mutate func(*protocol.SlotDefinition, *protocol.DeltaSnapshotData)
		want   error
	}{
		{"inactive", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { d.Active = false }, ErrDefinition},
		{"generation", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { d.Generation++ }, ErrDefinition},
		{"before effective tick", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { d.EffectiveTick = 104 }, ErrOldPage},
		{"reentry baseline", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { d.EffectiveTick = 101 }, ErrBaseline},
		{"wrong stream", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { s.StreamID++ }, ErrStream},
		{"new epoch delta", func(d *protocol.SlotDefinition, s *protocol.DeltaSnapshotData) { s.Epoch++ }, ErrBaseline},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			history := History{StreamID: 7}
			definitions := definitionsForTest(0)
			requireRestore(t, &history, snapshotForTest(100, 0, fullForTest(0, state)), &definitions)
			snapshot := snapshotForTest(103, 0, protocol.DeltaPublicRecord{Generation: 1, BaseAge: 3})
			test.mutate(&definitions[0], &snapshot)
			_, err := history.Restore(snapshot, &definitions, 0)
			if !errors.Is(err, test.want) {
				t.Fatalf("got %v want %v", err, test.want)
			}
			if history.Find(103) != nil {
				t.Fatal("rejected page changed history")
			}
		})
	}
	history := History{StreamID: 7}
	definitions := definitionsForTest(0)
	requireRestore(t, &history, snapshotForTest(100, 0, fullForTest(0, state)), &definitions)
	definitions[0].EffectiveTick = 103
	reentry := fullForTest(0, state)
	reentry.Teleport = true
	requireRestore(t, &history, snapshotForTest(103, 0, reentry), &definitions)
	requireState(t, &history, 103, 0, 1, 103, state)
	if _, found := history.Lookup(100, 0, 1, 103); found {
		t.Fatal("old AOI interval reused after reentry")
	}
	definitions[0].Generation = 2
	newGeneration := fullForTest(0, state)
	newGeneration.Generation = 2
	requireRestore(t, &history, snapshotForTest(106, 0, newGeneration), &definitions)
	requireState(t, &history, 106, 0, 2, 103, state)
	newEpoch := snapshotForTest(109, 0, newGeneration)
	newEpoch.Epoch = 1
	requireRestore(t, &history, newEpoch, &definitions)
	if history.Find(106) != nil {
		t.Fatal("old epoch retained")
	}
	_, err := history.Restore(snapshotForTest(106, 0, newGeneration), &definitions, 0)
	if !errors.Is(err, ErrOldPage) {
		t.Fatal("late old epoch accepted", err)
	}
}

func TestRestoreCopyReturnsToAcknowledgedState(t *testing.T) {
	history := History{StreamID: 7}
	definitions := definitionsForTest(0)
	stateA := protocol.PublicState{Position: [3]int32{-20000, 30000, 40000}, Alive: true, Yaw: 250}
	stateB := stateA
	stateB.Position[0] += 25
	stateB.Yaw = 1
	for _, test := range []struct {
		tick    uint32
		current protocol.PublicState
		full    bool
	}{
		{100, stateA, true},
		{103, stateB, false},
		{106, stateA, false},
	} {
		// ACKはtick100だけ届いた想定。tick103の表示値を基準にしない。
		record, err := protocol.EncodeDeltaPublicRecord(0, 1, test.current, stateA, test.tick-100, test.full, false)
		if err != nil {
			t.Fatal(err)
		}
		payload, _, err := protocol.EncodeDeltaSnapshot(test.tick, 1000, 0, 0, 7, 0, protocol.OwnState{Generation: 1}, [][]byte{record})
		if err != nil {
			t.Fatal(err)
		}
		snapshot, err := protocol.DecodeDeltaSnapshot(payload)
		if err != nil {
			t.Fatal(err)
		}
		requireRestore(t, &history, snapshot, &definitions)
		requireState(t, &history, test.tick, 0, 1, 90, test.current)
		if test.tick == 106 {
			if snapshot.Players[0].Mask != 0 {
				t.Fatal("unchanged acknowledged state did not use explicit COPY")
			}
		}
	}
}

func TestRestoreDeltaAcrossTickZeroAndEvictedBaseline(t *testing.T) {
	history := History{StreamID: 7}
	definitions := definitionsForTest(0)
	definitions[0].EffectiveTick = math.MaxUint32 - 10
	baseTick := uint32(math.MaxUint32 - 2)
	base := protocol.PublicState{Position: [3]int32{10000, -20000, 30000}}
	requireRestore(t, &history, snapshotForTest(baseTick, 0, fullForTest(0, base)), &definitions)
	copyRecord := protocol.DeltaPublicRecord{Generation: 1, BaseAge: 3}
	requireRestore(t, &history, snapshotForTest(0, 0, copyRecord), &definitions)
	requireState(t, &history, 0, 0, 1, definitions[0].EffectiveTick, base)
	if history.LatestTick != 0 {
		t.Fatal("tick zero treated as invalid")
	}
	for tick := uint32(1); tick <= 32; tick++ {
		requireRestore(t, &history, snapshotForTest(tick, 0, fullForTest(0, base)), &definitions)
	}
	copyRecord.BaseAge = 33
	_, err := history.Restore(snapshotForTest(33, 0, copyRecord), &definitions, 0)
	if !errors.Is(err, ErrBaseline) {
		t.Fatal("evicted tick-zero baseline reused", err)
	}
	if history.Count != protocol.SnapshotHistoryLength {
		t.Fatal("history count escaped bound")
	}
}

func TestHistoryReceiptsFairAndOnlyCompletedPages(t *testing.T) {
	history := History{StreamID: 7}
	want := map[protocol.SnapshotReceipt]bool{}
	for tick := uint32(100); tick < 132; tick++ {
		frame := history.Put(tick, 0, 0)
		frame.SentMask = 5
		want[protocol.SnapshotReceipt{Tick: tick, Page: 0}] = true
		want[protocol.SnapshotReceipt{Tick: tick, Page: 2}] = true
	}
	seen := map[protocol.SnapshotReceipt]int{}
	for iteration := 0; iteration < 128; iteration++ {
		receipts := history.Receipts()
		if len(receipts) > protocol.SnapshotAckEntriesPerCommand {
			t.Fatal("ack exceeded packet bound")
		}
		withinPacket := map[protocol.SnapshotReceipt]bool{}
		for _, receipt := range receipts {
			if !want[receipt] {
				t.Fatal("unreceived page acknowledged", receipt)
			}
			if withinPacket[receipt] {
				t.Fatal("same ack repeated within one command")
			}
			withinPacket[receipt] = true
			seen[receipt]++
		}
	}
	for receipt := range want {
		if seen[receipt] < 2 {
			t.Fatal("ack was not fairly repeated", receipt, seen[receipt])
		}
	}
	history.Put(200, 0, 0)
	if len(history.Receipts()) != 0 {
		t.Fatal("expired pages remained ack eligible")
	}
}
