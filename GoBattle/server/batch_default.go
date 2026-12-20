// 通常の UDP 送信方式の選択を担当するファイル。

//go:build !linux || !sendmmsg

package server

import "net"

// batchBackend は計測結果に記録する、この環境でのバッチ送信方式名。
const batchBackend = "WriteToUDP"

// 一括送信を有効にしない構成ではnilを返し、共通のWriteToUDP経路へ任せる。
func newBatchWriter(connection *net.UDPConn) func([]outboundDatagram) (int, error) {
	return nil
}
