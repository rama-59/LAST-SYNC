package lobby

import "net"

// chatSender は接続ごとのWriteLoopからだけ利用する。送信済みのバイト数を返し、再送の重複を防ぐ。
type chatSender interface {
	writer(*net.TCPConn) func([]byte) (int, error)
	close()
}
