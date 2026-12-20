//go:build !linux || !cgo || !liburing

package lobby

import "errors"

// newChatSender は未対応ビルドでの有効化を拒否し、通常送信を実験結果に混ぜない。
func newChatSender(_ int, _ func(string, ...any)) (chatSender, error) {
	return nil, errors.New("experimental chat io_uring requires Linux, CGO_ENABLED=1 and -tags liburing")
}
