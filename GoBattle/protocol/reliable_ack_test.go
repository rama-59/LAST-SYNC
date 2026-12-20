// 信頼配送における受信確認の検証を検証するテスト。

package protocol

import "testing"

// TestReliableFutureAckは未送信の未来番号で再送キューを破棄しないことを確認する。
func TestReliableFutureAck(t *testing.T) {
	var channel ReliableChannel
	if err := channel.Queue(Ping, EncodePong(1, 0)); err != nil {
		t.Fatal(err)
	}
	channel.OnAck(2)
	if channel.Pending() != 1 {
		t.Fatal("future ACK retired backlog")
	}
	channel.OnAck(1)
	if channel.Pending() != 0 {
		t.Fatal("valid ACK did not retire backlog")
	}
}
