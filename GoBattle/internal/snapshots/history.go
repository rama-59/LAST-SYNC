// スナップショットの履歴保持、基準検索と受信確認を担当するファイル。

// Package snapshots はSnapshot配送専用の固定容量履歴。シミュレーションの巻き戻し履歴とは別物。
package snapshots

import "hkframework/battle/protocol"

// Entry は1スロット分の送信（受信）済み状態。差分の基準として参照する。
type Entry struct {
	State          protocol.PublicState // そのTickで送った公開状態。
	Generation     uint32               // スロットの世代。
	VisibilityTick uint32               // 可視範囲に入ったTick。可視範囲を出入りした後の古い基準を使わないために照合する。
	Page           byte                 // このレコードを載せたページ番号。
	Flags          byte                 // bit0=有効、bit1=完全状態で送った、bit2=変化なし（コピー）の差分。
	Bytes          byte                 // このレコードの符号化サイズ（byte、計測用）。
	Reason         byte                 // 完全状態で送った理由（1=定期、2=基準なし、3=可視範囲変更、4=基準期限切れ、5=差分が小さくならない、6=最終）。
}

// Frame は1Tick分のスナップショット履歴。
type Frame struct {
	Tick                                  uint32                       // スナップショットのTick。
	Epoch, PageCount, SentMask, AckedMask byte                         // Epoch: 試合世代、PageCount: ページ数、SentMask: 送信成功したページ、AckedMask: 受領確認を報告したページ。
	AtNS                                  int64                        // 作成時刻（ns）。基準の有効期限判定に使う。
	Flags                                 uint32                       // 0 なら未使用の枠、非0なら使用中。
	_                                     [12]byte                     // 構造体サイズを固定値（テストで検査）に揃えるための詰め物。
	Entries                               [protocol.MaxWireSlots]Entry // スロットごとの状態。
}

// 値だけを保持し、エントリーから可変長バッファを参照しない。
type History struct {
	Frames                    [protocol.SnapshotHistoryLength]Frame // 固定容量のフレーム枠。
	StreamID                  uint64                                // この履歴が属する送信ストリームID。
	LatestTick                uint32                                // 記録済みの最新Tick。
	Next, Count, Epoch, Flags byte                                  // Next: 予備（現在未使用）、Count: 使用中のフレーム枠数、Epoch: 現在の試合世代、Flags: 非0なら一度でも記録済み。
	AckCursor                 uint16                                // 受領確認を公平に巡回報告するための次の走査位置。
	_                         [14]byte                              // 構造体サイズを固定値（テストで検査）に揃えるための詰め物。
}

// Reset は接続のストリームIDを維持し、epoch変更前の履歴とACK状態を破棄する。
func (history *History) Reset(epoch byte) {
	stream := history.StreamID
	*history = History{StreamID: stream, Epoch: epoch}
}

// Find は指定Tickのフレームを返す。履歴になければ nil。
func (history *History) Find(tick uint32) *Frame {
	for index := range history.Frames {
		frame := &history.Frames[index]
		if frame.Flags == 0 {
			continue
		}
		if frame.Tick == tick {
			return frame
		}
	}
	return nil
}

// Put は受信順のLRUにしない。遅延した古いページで新しい基準を追い出さない。
func (history *History) Put(tick uint32, epoch byte, nowNS int64) *Frame {
	if history.Flags != 0 {
		if tick-history.LatestTick == 1<<31 {
			return nil
		}
		if epoch != history.Epoch {
			if !protocol.TickAfter(tick, history.LatestTick) {
				return nil
			}
			history.Reset(epoch)
		}
	}
	if frame := history.Find(tick); frame != nil {
		return frame
	}
	index := -1
	for i := range history.Frames {
		if history.Frames[i].Flags == 0 {
			index = i
			break
		}
	}
	if index < 0 {
		index = 0
		for i := 1; i < len(history.Frames); i++ {
			if protocol.TickAfter(history.Frames[index].Tick, history.Frames[i].Tick) {
				index = i
			}
		}
		if !protocol.TickAfter(tick, history.Frames[index].Tick) {
			return nil
		}
	} else {
		history.Count++
	}
	if history.Flags == 0 {
		history.LatestTick = tick
	} else if protocol.TickAfter(tick, history.LatestTick) {
		history.LatestTick = tick
	}
	history.Flags, history.Epoch = 1, epoch
	frame := &history.Frames[index]
	*frame = Frame{Tick: tick, Epoch: epoch, AtNS: nowNS, Flags: 1}
	return frame
}

// Lookup は送信済みページと世代・可視範囲が一致する場合だけ差分基準を返す。
func (history *History) Lookup(tick uint32, slot byte, generation, visibility uint32) (protocol.PublicState, bool) {
	frame := history.Find(tick)
	if frame == nil {
		return protocol.PublicState{}, false // そのTickの記録が履歴にない（古くて追い出された、または未送信）。
	}
	entry := frame.Entries[slot]
	if entry.Flags == 0 {
		return protocol.PublicState{}, false // そのスロットはこのTickで記録されていない。
	}
	if frame.SentMask&(1<<entry.Page) == 0 {
		return protocol.PublicState{}, false // 載せたページの送信が成功していないため、相手が持っている保証がない。
	}
	if entry.Generation != generation {
		return protocol.PublicState{}, false // スロットの世代が違う（別プレイヤーの状態）ため基準に使えない。
	}
	if entry.VisibilityTick != visibility {
		return protocol.PublicState{}, false // 可視範囲の出入りをまたいだ古い状態のため基準に使えない。
	}
	return entry.State, true
}

// Receipts は初回報告1枠と公平な反復2枠を分離し、新着だけで古いACKを飢餓にしない。
func (history *History) Receipts() []protocol.SnapshotReceipt {
	result := make([]protocol.SnapshotReceipt, 0, protocol.SnapshotAckEntriesPerCommand)
	eligible := func(index int) bool {
		frame := &history.Frames[index/protocol.SnapshotMaxPages]
		if frame.Flags == 0 {
			return false // 未使用の枠には確認するものがない。
		}
		if history.LatestTick-frame.Tick > protocol.SnapshotBaselineMaxAgeTicks {
			return false // 差分基準として使える期間を過ぎたため、確認しても意味がない。
		}
		return frame.SentMask&(1<<(index%protocol.SnapshotMaxPages)) != 0
	}
	oldest := -1
	const capacity = protocol.SnapshotHistoryLength * protocol.SnapshotMaxPages
	for index := 0; index < capacity; index++ {
		if !eligible(index) {
			continue
		}
		frame := &history.Frames[index/protocol.SnapshotMaxPages]
		if frame.AckedMask&(1<<(index%protocol.SnapshotMaxPages)) != 0 {
			continue
		}
		if oldest >= 0 {
			if !protocol.TickAfter(history.Frames[oldest/protocol.SnapshotMaxPages].Tick, frame.Tick) {
				continue
			}
		}
		oldest = index
	}
	appendReceipt := func(index int) {
		frame := &history.Frames[index/protocol.SnapshotMaxPages]
		page := byte(index % protocol.SnapshotMaxPages)
		result = append(result, protocol.SnapshotReceipt{Tick: frame.Tick, Page: page})
		frame.AckedMask |= 1 << page
	}
	if oldest >= 0 {
		appendReceipt(oldest)
	}
	for scanned := 0; scanned < capacity; scanned++ {
		if len(result) == protocol.SnapshotAckEntriesPerCommand {
			break
		}
		index := int(history.AckCursor) % capacity
		history.AckCursor = uint16((index + 1) % capacity)
		if index == oldest {
			continue
		}
		if !eligible(index) {
			continue
		}
		appendReceipt(index)
	}
	return result
}
