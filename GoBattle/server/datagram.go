// UDP データグラムの送信とバッチ処理を担当するファイル。

package server

import (
	"errors"
	"fmt"
	"net"
	"time"

	"hkframework/battle/protocol"
)

// maxBatchDatagrams は一度のバッチ送信でまとめるデータグラムの上限数。
const maxBatchDatagrams = protocol.MaxBatchDatagrams

// outboundDatagram は送信待ちの UDP データグラム1件。
type outboundDatagram struct {
	id      uint32              // 送信先のクライアントID（計測・送信結果の通知用）。
	kind    protocol.PacketType // 中身のパケット種別（計測用）。
	data    []byte              // 符号化済みのパケット全体。
	address *net.UDPAddr        // 送信先アドレス。
}

// canBatch はこのパケットを今すぐ送らずバッチ送信へ回せるかを返す。
func (server *Server) canBatch(kind protocol.PacketType) bool {
	if !server.inDeliveryTick {
		return false // 配信Tickの処理中でなければ即送する。
	}
	if server.batchWriter == nil {
		return false // バッチ送信が無効なら即送する。
	}
	// ACK、Reliable、当事者のDamageは従来どおり即送する。
	switch kind {
	case protocol.QuantizedSnapshot, protocol.SnapshotEvents, protocol.CombatEvents:
		return true
	}
	return false // ACK・信頼配送・ダメージなど遅らせたくない種類は即送する。
}

// recordDatagram は実送信の結果を差分履歴と計測へ反映する。キュー登録時点では送信済みにしない。
func (server *Server) recordDatagram(packet outboundDatagram, size int, err error, now time.Time) {
	server.snapshotWritten(packet, size, err)
	server.recordTraffic(packet.data, packet.address, true, size, err, now)
	if server.metrics == nil {
		return
	}
	server.metrics.sent(packet.id, packet.kind, size, err, now)
	if err == nil {
		server.metrics.sentDetails(packet.id, packet.kind, packet.data[protocol.HeaderSize:], packet.address, now)
	}
}

// writeDatagram はデータグラムを1つ即座に送り、計測値を記録する。
func (server *Server) writeDatagram(packet outboundDatagram) error {
	var started time.Time
	if server.metrics != nil {
		started = metricNow()
	}
	size, err := server.connection.WriteToUDP(packet.data, packet.address)
	if server.metrics != nil {
		finished := metricNow()
		server.metrics.detail.wrote(started, finished, packet.id, packet.kind)
		server.recordDatagram(packet, size, err, finished)
	} else {
		var finished time.Time
		if server.traffic != nil && server.traffic.record.Status == "running" {
			finished = time.Now()
		}
		server.recordDatagram(packet, size, err, finished)
	}
	if errors.Is(err, net.ErrClosed) {
		return err
	}
	// 到達不能な一接続のために他の参加者を止めない。再送/タイムアウトが回復を扱う。
	return nil
}

// flushDatagrams はバッチ送信待ちのデータグラムをまとめて送る。
func (server *Server) flushDatagrams() error {
	if len(server.batchPending) == 0 {
		return nil
	}
	// 成功と失敗のどちらでも、今回の送信待ちを次のバッチへ残さない。
	defer func() {
		clear(server.batchPending)
		server.batchPending = server.batchPending[:0]
	}()
	started := metricNow()
	count, err := server.batchWriter(server.batchPending)
	finished := metricNow()
	if server.metrics != nil {
		server.metrics.detail.wrote(started, finished, 0, 0)
	}
	// 送信済み件数が範囲外なら、スライス参照や送信結果の記録を行わない。
	if count < 0 {
		return fmt.Errorf("invalid batch completion count")
	}
	if count > len(server.batchPending) {
		return fmt.Errorf("invalid batch completion count")
	}
	for _, packet := range server.batchPending[:count] {
		server.recordDatagram(packet, len(packet.data), nil, finished)
	}
	if errors.Is(err, net.ErrClosed) {
		return err
	}
	// 部分成功時に成功済みの先頭を再送しない。残りだけ通常送信へ戻し、無限リトライを避ける。
	for _, packet := range server.batchPending[count:] {
		if err = server.writeDatagram(packet); err != nil {
			return err
		}
	}
	return nil
}
