// 接続先ごとのスナップショット配信タイミングを検証するテスト。

package server

import (
	"testing"
)

func TestStaggerCadenceAndFinalState(t *testing.T) {
	battle := &Server{settings: DefaultSettings(), slotByClient: map[uint32]byte{2: 0, 99: 1, 300: 2}}
	if err := battle.SetDeliveryOptions(DeliveryOptions{Stagger: true}); err != nil {
		t.Fatal(err)
	}
	for id, slot := range battle.slotByClient {
		last, count := -1, 0
		for tick := 0; tick < 60; tick++ {
			battle.tick = uint32(tick)
			if !battle.peerPhaseDue(&session{id: id}) {
				continue
			}
			if tick%3 != int(slot) {
				t.Fatal("phase followed ClientID instead of slot")
			}
			if last >= 0 {
				if tick-last != 3 {
					t.Fatal("snapshot cadence changed")
				}
			}
			last, count = tick, count+1
		}
		if count != 20 {
			t.Fatal("not 20Hz", count)
		}
	}
	battle.ended = true
	if !battle.peerPhaseDue(&session{id: 99}) {
		t.Fatal("final snapshot delayed")
	}
	battle.finalSent = true
	if battle.shouldBroadcastSnapshot() {
		t.Fatal("final snapshot repeatedly queued")
	}
}
