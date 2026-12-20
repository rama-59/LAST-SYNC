// Linux 向け UDP バッチ送信方式の選択を担当するファイル。

//go:build linux && sendmmsg

package server

import (
	"net"

	"golang.org/x/net/ipv4"
)

// batchBackend は計測結果に記録する、この環境でのバッチ送信方式名。
const batchBackend = "linux/ipv4.WriteBatch (when enabled and IPv4)"

// newBatchWriter はIPv4ソケットでのみ一括送信を有効にする。非対応時は呼び出し元が通常送信を使う。
func newBatchWriter(connection *net.UDPConn) func([]outboundDatagram) (int, error) {
	address, ok := connection.LocalAddr().(*net.UDPAddr)
	if !ok {
		return nil
	}
	if address.IP.To4() == nil {
		return nil
	}
	writer := ipv4.NewPacketConn(connection)
	return func(packets []outboundDatagram) (int, error) {
		messages := make([]ipv4.Message, len(packets))
		for index, packet := range packets {
			messages[index] = ipv4.Message{Buffers: [][]byte{packet.data}, Addr: packet.address}
		}
		return writer.WriteBatch(messages, 0)
	}
}
