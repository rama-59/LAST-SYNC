// 差分ページの基準と定義の検証、および状態の復元を担当するファイル。

package snapshots

import (
	"errors"

	"hkframework/battle/protocol"
)

// ErrBaseline は差分の基準となる状態が受信履歴にないときに返す。
var ErrBaseline = errors.New("snapshot baseline unavailable")

// ErrDefinition はスロット定義を受け取っていないスロットのレコードを受けたときに返す。
var ErrDefinition = errors.New("snapshot definition unavailable")

// ErrOldPage は受信履歴の範囲より古いページを受けたときに返す。
var ErrOldPage = errors.New("snapshot page outside receive history")

// ErrStream は受信したストリームIDが接続のものと一致しないときに返す。
var ErrStream = errors.New("snapshot stream mismatch")

// Restoreは表示状態を入力にしない。正確な基準tickから公開部全件を復元できたときだけページを確定する。
func (history *History) Restore(snapshot protocol.DeltaSnapshotData, definitions *[protocol.MaxWireSlots]protocol.SlotDefinition, nowNS int64) (*Frame, error) {
	// 別ストリームのページを現在の受信履歴と混ぜない。
	if snapshot.StreamID != history.StreamID {
		return nil, ErrStream
	}
	if history.Flags != 0 {
		if snapshot.Epoch != history.Epoch {
			if !protocol.TickAfter(snapshot.Tick, history.LatestTick) {
				return nil, ErrOldPage
			}
		}
	}
	// 各レコードを一時領域で復元し、基準や定義が一つでも欠けたページを履歴に反映しない。
	var staged [protocol.MaxWireSlots]Entry
	for _, record := range snapshot.Players {
		definition := definitions[record.Slot]
		if !definition.Active {
			return nil, ErrDefinition
		}
		if definition.Generation != record.Generation {
			return nil, ErrDefinition
		}
		visibility := uint32(0)
		if definition.Scoped {
			visibility = definition.EffectiveTick
			if protocol.TickAfter(visibility, snapshot.Tick) {
				return nil, ErrOldPage
			}
		}
		base := protocol.PublicState{}
		// 差分は同じ世代と可視範囲の基準が取得できた場合だけ復元する。
		if !record.Absolute {
			if snapshot.Epoch != history.Epoch {
				return nil, ErrBaseline
			}
			var found bool
			base, found = history.Lookup(snapshot.Tick-record.BaseAge, record.Slot, record.Generation, visibility)
			if !found {
				return nil, ErrBaseline
			}
		}
		state, err := protocol.ResolveDeltaPublic(record, base)
		if err != nil {
			return nil, err
		}
		staged[record.Slot] = Entry{State: state, Generation: record.Generation, VisibilityTick: visibility, Page: snapshot.Page, Flags: 1}
	}
	if previous := history.Find(snapshot.Tick); previous != nil {
		if previous.SentMask&(1<<snapshot.Page) != 0 {
			// 同じページ番号の再受信でも現在の定義と内容を検証し、退場前の表示を復活させない。
			count := 0
			for slot, entry := range previous.Entries {
				if entry.Flags == 0 {
					continue
				}
				if entry.Page != snapshot.Page {
					continue
				}
				count++
				if entry != staged[slot] {
					return nil, protocol.ErrQuantized
				}
			}
			if count != len(snapshot.Players) {
				return nil, protocol.ErrQuantized
			}
			return previous, nil
		}
	}
	frame := history.Put(snapshot.Tick, snapshot.Epoch, nowNS)
	if frame == nil {
		return nil, ErrOldPage
	}
	for _, record := range snapshot.Players {
		if frame.Entries[record.Slot].Flags != 0 {
			// 同tickの別ページに同じslotが出た場合は、送信側の不変なページ割当て違反。
			return nil, protocol.ErrQuantized
		}
	}
	for _, record := range snapshot.Players {
		frame.Entries[record.Slot] = staged[record.Slot]
	}
	frame.PageCount = max(frame.PageCount, snapshot.Page+1)
	frame.SentMask |= 1 << snapshot.Page
	return frame, nil
}
