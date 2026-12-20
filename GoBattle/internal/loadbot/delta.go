// 差分スナップショットの受信と復元を担当するファイル。

package loadbot

import (
	"time"
	"unsafe"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
)

// 表示中の値と復号用履歴を分離し、古いページでも将来の基準として保持する。
func (client *bot) deltaSnapshot(payload []byte, now time.Time) {
	snapshot, err := protocol.DecodeDeltaSnapshot(payload)
	if err != nil {
		client.result.InvalidPackets++
		return
	}
	if client.deltaHistory == nil {
		return
	}
	if snapshot.StreamID != client.deltaHistory.StreamID {
		return
	}
	client.result.DeltaHistoryBytes = unsafe.Sizeof(snapshots.History{})
	newTick := client.lastSnapshot.IsZero()
	if protocol.TickAfter(snapshot.Tick, client.tick) {
		newTick = true
	}
	if newTick {
		client.tick, client.tickAt, client.epoch, client.lastSnapshot = snapshot.Tick, now, snapshot.Epoch, now
		client.recordProcessed(snapshot.Own.Sequence)
		if client.config.PlayMatch {
			client.updatePlayPosition(snapshot)
		}
	}
	measured := !now.Before(client.measureAt)
	frame, err := client.deltaHistory.Restore(snapshot, &client.definitions, now.Sub(client.started).Nanoseconds())
	if err != nil {
		if err == snapshots.ErrOldPage {
			return
		}
		client.result.DeltaFailures++
		if measured {
			client.result.DeltaFailuresSteady++
		}
		return
	}
	// 遅延ページは基準として保存しても、表示中の新しい状態を古いTickで上書きしない。
	for _, record := range snapshot.Players {
		if client.publicKnown[record.Slot] {
			if !protocol.TickAfter(snapshot.Tick, client.publicTicks[record.Slot]) {
				continue
			}
		}
		client.publicStates[record.Slot] = frame.Entries[record.Slot].State
		client.publicTicks[record.Slot] = snapshot.Tick
		client.publicKnown[record.Slot] = true
		if !client.publicEver[record.Slot] {
			client.publicEver[record.Slot] = true
			client.result.UniquePublicSlots++
		}
		if measured {
			client.result.PublicRecordsApplied++
		}
	}
	if measured {
		client.result.DeltaPages++
		client.result.Snapshots++
	}
}
