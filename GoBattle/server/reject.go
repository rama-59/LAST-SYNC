// 対応しないプロトコルバージョンへの拒否応答を担当するファイル。

package server

import (
	"encoding/binary"
	"errors"
	"net"
	"time"

	"hkframework/battle/protocol"
)

// rejectWindow は送信元ごとの拒否応答の回数制限枠。
type rejectWindow struct {
	start time.Time // 枠の開始時刻。
	count int       // 枠内で返した拒否応答の数。
}

// 拒否応答はセッションを作らず、固定ヘッダーと11バイト本文だけを返す。
// 未認証の送信元を保存し続けないよう、期限と最大件数の両方で制限する。
func (server *Server) rejectVersion(address *net.UDPAddr, payload []byte, now time.Time) error {
	const maxSources = 1024
	const repliesPerSecond = 2
	if len(payload) < 11 {
		return nil
	}
	if server.rejectWindows == nil {
		server.rejectWindows = make(map[string]rejectWindow)
	}
	// 全件掃除は最大毎秒一回。制限済みIPからの大量要求で毎回走査しない。
	if !now.Before(server.rejectCleanupAt) {
		for key, window := range server.rejectWindows {
			if now.Sub(window.start) >= time.Second {
				delete(server.rejectWindows, key)
			}
		}
		server.rejectCleanupAt = now.Add(time.Second)
	}
	key := address.IP.String()
	window, exists := server.rejectWindows[key]
	if exists {
		if now.Sub(window.start) >= time.Second {
			window = rejectWindow{start: now}
		}
	}
	if !exists {
		if len(server.rejectWindows) >= maxSources {
			return nil
		}
		window.start = now
	}
	if window.count >= repliesPerSecond {
		return nil
	}
	window.count++
	server.rejectWindows[key] = window
	return server.sendHandshakeRejection(address, 1)
}

func (server *Server) sendHandshakeRejection(address *net.UDPAddr, reason byte) error {
	body := make([]byte, 11)
	body[0] = reason
	binary.BigEndian.PutUint16(body[1:3], server.protocolVersion())
	binary.BigEndian.PutUint64(body[3:], server.fingerprint)
	return server.sendHandshakePacket(address, protocol.Reject, body)
}

// 入場前の応答は接続用の統計に混ぜず、UDP送信の結果だけを記録する。
func (server *Server) sendHandshakePacket(address *net.UDPAddr, kind protocol.PacketType, body []byte) error {
	packet, err := protocol.EncodePacket(protocol.Packet{Type: kind, Payload: body})
	if err != nil {
		return err
	}
	size, err := server.connection.WriteToUDP(packet, address)
	if server.traffic != nil && server.traffic.record.Status == "running" {
		// This unadmitted reply intentionally bypasses the existing per-client
		// performance metrics, but belongs in total successful socket traffic.
		server.recordTraffic(packet, address, true, size, err, time.Now())
	}
	if errors.Is(err, net.ErrClosed) {
		return err
	}
	// 到達不能な要求元で他の試合参加者を停止しない。
	return nil
}
