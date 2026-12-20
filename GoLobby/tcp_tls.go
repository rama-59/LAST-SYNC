// TCP リスナーの TLS 設定とハンドシェイクを担当するファイル。

// TCP窓口のTLS設定・待受制限・ハンドシェイクを担当する。TLS確立後にロビーフレーム処理を開始する。
package lobby

import (
	"context"
	"crypto/tls"
	"errors"
	"fmt"
	"net"
	"time"
)

// LoadTCPTLSConfigはTCP専用の証明書設定を読み込む。HTTP用の設定は変更しない。
func LoadTCPTLSConfig(_certificatePath, _keyPath string) (*tls.Config, error) {
	if _certificatePath == "" {
		if _keyPath != "" {
			// 片方だけの指定を平文運転へ置き換えない。
			return nil, errors.New("TCP TLS requires both certificate and key paths")
		}

		// 証明書指定なしの平文は、別途ValidateTCPListenでループバックに限定する。
		return nil, nil
	}

	if _keyPath == "" {
		// 証明書だけでは秘密鍵によるサーバー認証ができない。
		return nil, errors.New("TCP TLS requires both certificate and key paths")
	}

	certificate, loadError := tls.LoadX509KeyPair(_certificatePath, _keyPath)
	if loadError != nil {
		// 読込・形式・鍵の不一致は明示エラーとし、平文へ切り替えない。
		return nil, fmt.Errorf("load TCP TLS certificate/key: %w", loadError)
	}

	return &tls.Config{
		MinVersion:   tls.VersionTLS12,
		Certificates: []tls.Certificate{certificate},
	}, nil
}

// ValidateTCPListenはbind前にも使用し、設定ミスで平文の公開ソケットを開かない。
func ValidateTCPListen(_address string, _isTLSConfigured bool) error {
	host, _, addressError := net.SplitHostPort(_address)
	if addressError != nil {
		// ホストとポートが確定しない指定では、待受を開始しない。
		return errors.New("TCP listen address must be host:port")
	}

	if _isTLSConfigured {
		return nil
	}

	address := net.ParseIP(host)
	if address == nil {
		// DNS名は解決結果が変わり得るため、平文のローカル指定として認めない。
		return errors.New("plaintext TCP requires a literal loopback address; configure TCP TLS for remote access")
	}

	if !address.IsLoopback() {
		// ANY・LAN・公開IPの平文待受は、ソケットを開く前に拒否する。
		return errors.New("plaintext TCP requires a literal loopback address; configure TCP TLS for remote access")
	}

	return nil
}

// CompleteTLSHandshakeはTLS接続だけを専用期限とサーバー終了コンテキストで確立する。成功後は通常の送受信期限へ切り替える。
func (_peer *tcpPeer) CompleteTLSHandshake() error {
	connection, isTLS := _peer.connection.(*tls.Conn)
	if !isTLS {
		// 明示したループバック平文接続にはTLSハンドシェイクがない。
		return nil
	}

	deadline := time.Now().Add(_peer.server.config.TLSHandshakeTimeout)
	if !_peer.joinDeadline.IsZero() {
		if _peer.joinDeadline.Before(deadline) {
			deadline = _peer.joinDeadline
		}
	}
	if deadlineError := connection.SetDeadline(deadline); deadlineError != nil {
		// ハンドシェイク中の読み書きを有限時間にできなければ接続を処理しない。
		return deadlineError
	}

	handshakeContext, cancelHandshake := context.WithDeadline(_peer.server.connectionContext, deadline)
	handshakeError := connection.HandshakeContext(handshakeContext)
	cancelHandshake()
	if handshakeError != nil {
		// TLS未確立の相手へPING・状態通知を送り、JOINを受理することはない。
		return handshakeError
	}

	// 以降の有効パケット期限と書込期限は既存のReadLoop/WriteLoopで個別に設定する。
	return connection.SetDeadline(time.Time{})
}
