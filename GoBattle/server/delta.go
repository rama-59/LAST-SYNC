// 接続先ごとの差分送信履歴、受信確認と基準管理を担当するファイル。

package server

import (
	"crypto/rand"
	"encoding/binary"
	"time"
	"unsafe"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
)

// snapshotReference は接続先が受信確認した差分基準を、スロットの世代と可視範囲に結び付ける。
type snapshotReference struct {
	Tick, Generation, VisibilityTick uint32  // Tick: 基準のTick、Generation: スロットの世代、VisibilityTick: 可視範囲に入ったTick。
	Valid                            byte    // 非0なら有効な基準。
	_                                [3]byte // 構造体サイズを揃えるための詰め物。
}

// snapshotFullClock はスロットごとに最後に完全状態を送った時点。定期的な完全送信の判定に使う。
type snapshotFullClock struct {
	AtNS  int64   // 送った時刻（ns）。
	Tick  uint32  // 送ったTick。
	Valid byte    // 非0なら有効。
	_     [3]byte // 構造体サイズを揃えるための詰め物。
}

// snapshotSender は接続ごとに送信履歴、ACK済み基準、完全状態を最後に送った時刻を持つ。
type snapshotSender struct {
	snapshots.History                                          // 送信履歴（差分基準の候補）。
	Baselines         [protocol.MaxWireSlots]snapshotReference // スロットごとの受領確認済みの差分基準。
	Full              [protocol.MaxWireSlots]snapshotFullClock // スロットごとに最後に完全状態を送った時点。
}

// deltaMetrics は差分スナップショットの計測値（JSON 出力用）。
type deltaMetrics struct {
	SnapshotHeaderBytes, OwnBytes, BundledEventBytes, SnapshotEnvelopeBytes uint64  // ヘッダー・本人状態・同梱イベント・外側包装それぞれの合計 byte。
	Full, Delta, Copy                                                       uint64  // 完全状態・差分・変化なし（コピー）で送ったレコード数。
	FullBytes, DeltaBytes, CopyBytes                                        uint64  // 上記それぞれの合計 byte。
	Periodic, Missing, ScopeChanged, Expired, NotSmaller, Final             uint64  // 完全状態で送った理由別の件数（定期・基準なし・可視範囲変更・期限切れ・差分が小さくない・最終）。
	AckEntries, AckAccepted, AckDuplicate, AckIgnored                       uint64  // 受け取った受領確認の件数と、そのうち採用・重複・無視した件数。
	AckExtensionBytes                                                       uint64  // 入力コマンドに付いた受領確認拡張の合計 byte。
	CurrentConnections, PeakConnections                                     int     // 現在と最大の接続数。
	BytesPerConnection                                                      uintptr // 1接続あたりの差分履歴のメモリ量（byte）。
}

// protocol用時計と同様、単調な経過時間で1秒の期限を判定する。wall clockの補正に依存しない。
var snapshotClockOrigin = time.Now()

// snapshotNowNS はスナップショット用の時計の経過時間（ns）を返す。
func snapshotNowNS() int64 { return time.Since(snapshotClockOrigin).Nanoseconds() }

// ensureDeltaPeer は接続専用のストリームIDと履歴を用意する。IDの生成に失敗した場合は状態を公開しない。
func (server *Server) ensureDeltaPeer(peer *session) error {

	if peer.quantized == nil {
		peer.quantized = &quantizedPeer{}
	}
	if peer.quantized.delta != nil {
		return nil
	}
	var nonce [8]byte
	for binary.BigEndian.Uint64(nonce[:]) == 0 {
		if _, err := rand.Read(nonce[:]); err != nil {
			return err
		}
	}
	peer.quantized.delta = &snapshotSender{}
	peer.quantized.delta.StreamID = binary.BigEndian.Uint64(nonce[:])
	peer.quantized.delta.Epoch = server.epoch
	if server.metrics != nil {
		metrics := &server.metrics.delta
		metrics.CurrentConnections++
		metrics.PeakConnections = max(metrics.PeakConnections, metrics.CurrentConnections)
		metrics.BytesPerConnection = unsafe.Sizeof(snapshotSender{})
	}
	return nil
}

// visibilityTick は peer から見て slot が可視範囲に入った（または出た）Tickを返す。
func (server *Server) visibilityTick(peer *session, slot byte) uint32 {

	return peer.quantized.interest.changed[slot]

}

// resetDeltaSlot は peer の slot に対する差分基準と完全送信時刻を捨て、次は完全状態で送らせる。
func (server *Server) resetDeltaSlot(peer *session, slot byte) {
	if peer.quantized.delta == nil {
		return
	}
	peer.quantized.delta.Baselines[slot] = snapshotReference{}
	peer.quantized.delta.Full[slot] = snapshotFullClock{}
}

// Snapshot ACKは入力sequenceの採用/重複判定に依存させない。
func (server *Server) acknowledgeSnapshots(peer *session, ack protocol.SnapshotAck) {
	if peer.quantized == nil {
		return
	}
	state := peer.quantized.delta
	if state == nil {
		return
	}
	var metrics *deltaMetrics
	if server.metrics != nil {
		if server.metrics.active(metricNow()) {
			metrics = &server.metrics.delta
			metrics.AckExtensionBytes += uint64(10 + 5*len(ack.Receipts))
		}
	}
	for _, receipt := range ack.Receipts {
		if metrics != nil {
			metrics.AckEntries++
		}
		frame := server.acknowledgedFrame(state, ack.StreamID, receipt)
		if frame == nil {
			if metrics != nil {
				metrics.AckIgnored++
			}
			continue
		}
		if metrics != nil {
			if frame.AckedMask&(1<<receipt.Page) != 0 {
				metrics.AckDuplicate++
			} else {
				metrics.AckAccepted++
			}
		}
		frame.AckedMask |= 1 << receipt.Page
		server.promoteSnapshotPage(peer, frame, receipt.Page)
	}
}

// 送信成功の記録と期限を確認してから、ページ内のエンティティだけを基準へ昇格する。
func (server *Server) acknowledgedFrame(state *snapshotSender, stream uint64, receipt protocol.SnapshotReceipt) *snapshots.Frame {
	if stream != state.StreamID {
		return nil
	}
	if protocol.TickAfter(receipt.Tick, server.tick-1) {
		return nil
	}
	if receipt.Page >= protocol.SnapshotMaxPages {
		return nil
	}
	frame := state.Find(receipt.Tick)
	if frame == nil {
		return nil
	}
	if frame.Epoch != server.epoch {
		return nil
	}
	if server.tick-1-frame.Tick > protocol.SnapshotBaselineMaxAgeTicks {
		return nil
	}
	if snapshotNowNS()-frame.AtNS > int64(protocol.SnapshotMaxAgeMilliseconds)*int64(time.Millisecond) {
		return nil
	}
	if frame.SentMask&(1<<receipt.Page) == 0 {
		return nil
	}
	return frame
}

// promoteSnapshotPage はACK済みページのうち、現在の世代と可視範囲に一致する状態だけを新しい基準にする。
func (server *Server) promoteSnapshotPage(peer *session, frame *snapshots.Frame, page byte) {
	state := peer.quantized.delta
	for slot, entry := range frame.Entries {
		if entry.Flags == 0 {
			continue
		}
		if entry.Page != page {
			continue
		}
		definition := server.wireSlots[slot].definition
		if !definition.Active {
			continue
		}
		if definition.Generation != entry.Generation {
			continue
		}
		if server.visibilityTick(peer, byte(slot)) != entry.VisibilityTick {
			continue
		}

		if !peer.quantized.interest.visible[slot] {
			continue
		}

		base := &state.Baselines[slot]
		if base.Valid != 0 {
			if !protocol.TickAfter(frame.Tick, base.Tick) {
				continue
			}
		}
		*base = snapshotReference{Tick: frame.Tick, Generation: entry.Generation, VisibilityTick: entry.VisibilityTick, Valid: 1}
	}
}

// deltaRecordは現在の量子化キャッシュとACK済み履歴だけを比べる。floatは参照しない。
func (server *Server) deltaRecord(peer *session, slot byte, tick uint32, nowNS int64) ([]byte, string, error) {
	state := peer.quantized.delta
	wire := &server.wireSlots[slot]
	visibility := server.visibilityTick(peer, slot)
	ref := state.Baselines[slot]
	base := protocol.PublicState{}
	reason := ""
	teleport := false

	teleport = peer.quantized.interest.absolute[slot]

	if ref.Valid != 0 {
		if ref.Generation != wire.definition.Generation {
			reason = "scope"
			teleport = true
		}
		if ref.VisibilityTick != visibility {
			reason = "scope"
			teleport = true
		}
	}
	// 終了状態、基準の欠落や期限切れでは差分を使わず完全状態に戻す。
	if server.ended {
		reason = "final"
	}
	if reason == "" {
		if teleport {
			reason = "scope"
		} else if ref.Valid == 0 {
			reason = "missing"
		}
	}
	if reason == "" {
		var exists bool
		base, exists = state.Lookup(ref.Tick, slot, ref.Generation, ref.VisibilityTick)
		if !exists {
			reason = "missing"
		} else {
			frame := state.Find(ref.Tick)
			if tick-ref.Tick > protocol.SnapshotBaselineMaxAgeTicks {
				reason = "expired"
			}
			if nowNS-frame.AtNS > int64(protocol.SnapshotMaxAgeMilliseconds)*int64(time.Millisecond) {
				reason = "expired"
			}
		}
	}
	// 基準が有効でも完全状態を定期送信し、差分だけに依存する期間を制限する。
	if reason == "" {
		full := state.Full[slot]
		if full.Valid == 0 {
			reason = "periodic"
		} else {
			if tick-full.Tick >= protocol.SnapshotFullIntervalTicks {
				reason = "periodic"
			}
			if nowNS-full.AtNS >= int64(protocol.SnapshotMaxAgeMilliseconds)*int64(time.Millisecond) {
				reason = "periodic"
			}
		}
	}
	record, err := protocol.EncodeDeltaPublicRecord(slot, wire.definition.Generation, wire.cached, base, tick-ref.Tick, reason != "", teleport)
	if err != nil {
		return nil, reason, err
	}
	if reason == "" {
		if record[0]&128 != 0 {
			reason = "not_smaller"
		}
	}
	return record, reason, nil
}

// observeDeltaRecord は送信に成功した差分レコード1件を計測値に加える。
func (server *Server) observeDeltaRecord(entry snapshots.Entry) {
	if server.metrics == nil {
		return
	}
	if !server.metrics.active(metricNow()) {
		return
	}
	m := &server.metrics.delta
	if entry.Flags&2 != 0 {
		m.Full++
		m.FullBytes += uint64(entry.Bytes)
		switch entry.Reason {
		case 1:
			m.Periodic++
		case 2:
			m.Missing++
		case 3:
			m.ScopeChanged++
		case 4:
			m.Expired++
		case 5:
			m.NotSmaller++
		case 6:
			m.Final++
		}
		return
	}
	m.Delta++
	m.DeltaBytes += uint64(entry.Bytes)
	if entry.Flags&4 != 0 {
		m.Copy++
		m.CopyBytes += uint64(entry.Bytes)
	}
}

// 実ソケット成功時にだけ履歴を確定する。外側Reliableの最終ページは新基準に使わない。
func (server *Server) snapshotWritten(packet outboundDatagram, size int, err error) {
	if err != nil {
		return
	}
	if size != len(packet.data) {
		return
	}

	payload := packet.data[protocol.HeaderSize:]
	bundledBytes := 0
	envelopeBytes := protocol.HeaderSize
	switch packet.kind {
	case protocol.SnapshotEvents:
		if len(payload) < 3 {
			return
		}
		length := int(binary.BigEndian.Uint16(payload[1:3]))
		if length > len(payload)-3 {
			return
		}
		bundledBytes = len(payload) - 3 - length
		envelopeBytes += 3
		payload = payload[3 : 3+length]
	case protocol.QuantizedSnapshot:
	default:
		return
	}
	if len(payload) < 23 {
		return
	}
	if payload[0] != protocol.DeltaSnapshotFormat {
		return
	}
	peer := server.sessions[packet.id]
	if peer == nil {
		return
	}
	if peer.quantized == nil {
		return
	}
	state := peer.quantized.delta
	if state == nil {
		return
	}
	frame := state.Find(binary.BigEndian.Uint32(payload[2:6]))
	if frame == nil {
		return
	}
	page := payload[22]
	if page >= protocol.SnapshotMaxPages {
		return
	}
	if server.metrics != nil {
		if server.metrics.active(metricNow()) {
			m := &server.metrics.delta
			m.SnapshotHeaderBytes += 23
			m.OwnBytes += uint64(payload[12])
			m.BundledEventBytes += uint64(bundledBytes)
			m.SnapshotEnvelopeBytes += uint64(envelopeBytes)
		}
	}
	if frame.SentMask&(1<<page) != 0 {
		return
	}
	frame.SentMask |= 1 << page
	for slot, entry := range frame.Entries {
		if entry.Flags&1 == 0 {
			continue
		}
		if entry.Page != page {
			continue
		}
		server.observeDeltaRecord(entry)
		interest := &peer.quantized.interest
		interest.lastSent[slot] = frame.Tick
		interest.absolute[slot] = false
		interest.age[slot] = 0
		if entry.Flags&2 != 0 {
			state.Full[slot] = snapshotFullClock{AtNS: frame.AtNS, Tick: frame.Tick, Valid: 1}
		}
	}
}

// 可変長の送信バッファを履歴に残さず、成功後の計測に必要な小さな分類だけを保存する。
func deltaEntryMetrics(record []byte, reason string) (byte, byte) {
	flags := byte(1)
	if record[0]&128 != 0 {
		flags |= 2
	} else {
		_, generationBytes := binary.Uvarint(record[1:])
		_, ageBytes := binary.Uvarint(record[1+generationBytes:])
		if record[1+generationBytes+ageBytes] == 0 {
			flags |= 4
		}
	}
	reasons := [...]string{"", "periodic", "missing", "scope", "expired", "not_smaller", "final"}
	for index, name := range reasons {
		if name == reason {
			return flags, byte(index)
		}
	}
	return flags, 0
}
