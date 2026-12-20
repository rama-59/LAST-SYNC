// TCP リスナーの TLS 設定とハンドシェイクを検証するテスト。

// メモリ内の試験用証明書と実TLS接続で、証明書検証・期限・終了処理・ロビー通信を確認する。
package lobby

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"errors"
	"fmt"
	"io"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

type tcpTLSFixture struct {
	serverConfig *tls.Config
	roots        *x509.CertPool
	rootDER      []byte
}

// 試験用の鍵・証明書はメモリだけに作り、ファイルやOS信頼ストアへ保存しない。
func NewTCPTLSFixture(_t *testing.T, _isExpired bool) tcpTLSFixture {
	return NewTCPTLSNamedFixture(_t, _isExpired, []string{"lobby.test"}, nil, x509.ExtKeyUsageServerAuth)
}

// NewTCPTLSNamedFixtureは名前・IP・用途・期限を指定した証明書と専用CAをメモリ内で作り、検証条件を制御する。
func NewTCPTLSNamedFixture(_t *testing.T, _isExpired bool, _dnsNames []string, _addresses []net.IP,
	_usage x509.ExtKeyUsage) tcpTLSFixture {
	_t.Helper()
	rootKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		_t.Fatal(err)
	}
	now := time.Now()
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if err != nil {
		_t.Fatal(err)
	}
	rootTemplate := &x509.Certificate{
		SerialNumber: serial, Subject: pkix.Name{CommonName: "Memory-only lobby test CA " + serial.Text(16)},
		NotBefore: now.Add(-24 * time.Hour), NotAfter: now.Add(24 * time.Hour),
		IsCA: true, BasicConstraintsValid: true,
		KeyUsage: x509.KeyUsageCertSign,
	}
	rootBytes, err := x509.CreateCertificate(rand.Reader, rootTemplate, rootTemplate, &rootKey.PublicKey, rootKey)
	if err != nil {
		_t.Fatal(err)
	}
	rootCertificate, err := x509.ParseCertificate(rootBytes)
	if err != nil {
		_t.Fatal(err)
	}
	serverKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		_t.Fatal(err)
	}
	serverTemplate := &x509.Certificate{
		SerialNumber: big.NewInt(2), DNSNames: _dnsNames, IPAddresses: _addresses,
		NotBefore: now.Add(-time.Hour), NotAfter: now.Add(time.Hour),
		KeyUsage:    x509.KeyUsageDigitalSignature,
		ExtKeyUsage: []x509.ExtKeyUsage{_usage},
	}
	if _isExpired {
		serverTemplate.NotBefore = now.Add(-2 * time.Hour)
		serverTemplate.NotAfter = now.Add(-time.Hour)
	}
	serverBytes, err := x509.CreateCertificate(rand.Reader, serverTemplate, rootCertificate, &serverKey.PublicKey, rootKey)
	if err != nil {
		_t.Fatal(err)
	}
	keyBytes, err := x509.MarshalPKCS8PrivateKey(serverKey)
	if err != nil {
		_t.Fatal(err)
	}
	certificatePEM := pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: serverBytes})
	keyPEM := pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: keyBytes})
	certificate, err := tls.X509KeyPair(certificatePEM, keyPEM)
	if err != nil {
		_t.Fatal(err)
	}
	roots := x509.NewCertPool()
	roots.AddCert(rootCertificate)
	return tcpTLSFixture{
		serverConfig: &tls.Config{MinVersion: tls.VersionTLS12, Certificates: []tls.Certificate{certificate}},
		roots:        roots,
		rootDER:      rootBytes,
	}
}

// StartTCPTLSTestは実TLSを処理するTCPサーバーを一時ポートで起動し、試験ごとの保存先と終了処理を用意する。
func StartTCPTLSTest(_t *testing.T, _config TCPConfig) (*Lobby, *TCPServer, string) {
	_t.Helper()
	lobby, _ := setup(_t, 2)
	if _config.ChatStore == nil {
		// 保存先を指定しない試験には、試験ごとに独立した実ファイルを用意する。
		store, err := OpenTCPChatStore(filepath.Join(_t.TempDir(), "chat.jsonl"))
		if err != nil {
			_t.Fatal(err)
		}

		_t.Cleanup(func() { store.Close() })
		_config.ChatStore = store
	}

	server, err := NewTCPServer(lobby, _config)
	if err != nil {
		_t.Fatal(err)
	}
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		_t.Fatal(err)
	}
	done := make(chan error, 1)
	go func() { done <- server.Serve(listener) }()
	_t.Cleanup(func() {
		server.Close()
		if err := <-done; err != nil {
			_t.Error(err)
		}
	})
	return lobby, server, listener.Addr().String()
}

// DialTCPTLSTestは試験用CAとlobby.testの名前検証を有効にしたまま接続する。証明書検証は省略しない。
func DialTCPTLSTest(_t *testing.T, _address string, _fixture tcpTLSFixture) *tcpTestClient {
	_t.Helper()
	connection, err := tls.DialWithDialer(&net.Dialer{Timeout: time.Second}, "tcp4", _address, &tls.Config{
		MinVersion: tls.VersionTLS12, RootCAs: _fixture.roots, ServerName: "lobby.test",
	})
	if err != nil {
		_t.Fatal(err)
	}
	_t.Cleanup(func() { connection.Close() })
	return &tcpTestClient{conn: connection}
}

// WaitTCPTLSPeersはTLS確立中も含めた接続登録数が期待値になるまで待ち、受付・終了の非同期処理を同期する。
func WaitTCPTLSPeers(_t *testing.T, _server *TCPServer, _expected int) {
	_t.Helper()
	WaitTCPCondition(_t, func() bool {
		_server.connectionMutex.Lock()
		defer _server.connectionMutex.Unlock()
		return len(_server.peers) == _expected
	})
}

// TestTCPTLSListenPolicyAndLoadErrorsは平文待受をIPリテラルのループバックに制限し、不足・読込不能の証明書設定を拒否することを確認する。
func TestTCPTLSListenPolicyAndLoadErrors(_t *testing.T) {
	for _, address := range []string{"0.0.0.0:8081", "[::]:8081", "192.0.2.1:8081", "localhost:8081", ":8081"} {
		if ValidateTCPListen(address, false) == nil {
			_t.Fatalf("plaintext public/DNS address accepted: %s", address)
		}
		if err := ValidateTCPListen(address, true); err != nil {
			_t.Fatal(err)
		}
	}
	for _, address := range []string{"127.0.0.1:0", "[::1]:0"} {
		if err := ValidateTCPListen(address, false); err != nil {
			_t.Fatal(err)
		}
	}
	if ValidateTCPListen("not-an-endpoint", true) == nil {
		_t.Fatal("malformed TLS address accepted")
	}
	for _, paths := range [][2]string{{"certificate", ""}, {"", "key"}, {"does-not-exist-cert", "does-not-exist-key"}} {
		config, err := LoadTCPTLSConfig(paths[0], paths[1])
		if err == nil {
			_t.Fatal("missing or unreadable TLS settings succeeded")
		}
		if config != nil {
			_t.Fatal("invalid TLS settings returned a usable config")
		}
	}
	config, err := LoadTCPTLSConfig("", "")
	if err != nil {
		_t.Fatal(err)
	}
	if config != nil {
		_t.Fatal("explicit loopback plaintext unexpectedly enabled TLS")
	}
}

// TestTCPTLSRejectsInvalidServerConfigurationは証明書なし・無期限の確立待ち・矛盾したTLS世代設定ではサーバーを生成しないことを確認する。
func TestTCPTLSRejectsInvalidServerConfiguration(_t *testing.T) {
	lobby, _ := setup(_t, 2)
	store, err := OpenTCPChatStore(filepath.Join(_t.TempDir(), "chat.jsonl"))
	if err != nil {
		_t.Fatal(err)
	}
	defer store.Close()
	fixture := NewTCPTLSFixture(_t, false)
	for _, scenario := range []string{"no-certificate", "no-timeout", "invalid-versions"} {
		_t.Run(scenario, func(_t *testing.T) {
			config := DefaultTCPConfig()
			config.ChatStore = store
			config.TLSConfig = fixture.serverConfig.Clone()
			switch scenario {
			case "no-certificate":
				config.TLSConfig.Certificates = nil
			case "no-timeout":
				config.TLSHandshakeTimeout = 0
			case "invalid-versions":
				config.TLSConfig.MaxVersion = tls.VersionTLS11
			}
			if server, err := NewTCPServer(lobby, config); err == nil {
				server.Close()
				_t.Fatal("invalid TLS configuration accepted")
			}
		})
	}
}

// TestTCPTLSVersionPolicyAndConfigIsolationは呼び出し元設定を変更せずTLS 1.2以上を要求し、実接続で1.2/1.3の成功と1.1の拒否を確認する。
func TestTCPTLSVersionPolicyAndConfigIsolation(_t *testing.T) {
	fixture := NewTCPTLSFixture(_t, false)
	fixture.serverConfig.MinVersion = tls.VersionTLS10
	config := DefaultTCPConfig()
	config.TLSConfig = fixture.serverConfig
	_, server, address := StartTCPTLSTest(_t, config)

	if server.config.TLSConfig == fixture.serverConfig {
		_t.Fatal("server retained the caller's mutable config pointer")
	}
	if fixture.serverConfig.MinVersion != tls.VersionTLS10 {
		_t.Fatal("server modified the caller's TLS configuration")
	}
	if server.config.TLSConfig.MinVersion != tls.VersionTLS12 {
		_t.Fatal("server did not enforce the TLS 1.2 minimum")
	}

	// 呼び出し元の設定を後から変更しても、確定済みのサーバー設定へ伝播させない。
	fixture.serverConfig.MinVersion = tls.VersionTLS13
	for _, version := range []uint16{tls.VersionTLS12, tls.VersionTLS13, tls.VersionTLS11} {
		clientConfig := &tls.Config{
			MinVersion: version,
			MaxVersion: version,
			RootCAs:    fixture.roots,
			ServerName: "lobby.test",
		}
		connection, err := tls.DialWithDialer(&net.Dialer{Timeout: time.Second}, "tcp4", address, clientConfig)
		if version == tls.VersionTLS11 {
			// 旧世代だけを提示するクライアントには、平文や下位版へ切り替えず失敗を返す。
			if connection != nil {
				connection.Close()
			}
			if err == nil {
				_t.Fatal("TLS 1.1 was accepted")
			}
			continue
		}

		if err != nil {
			_t.Fatal(err)
		}
		negotiatedVersion := connection.ConnectionState().Version
		connection.Close()
		if negotiatedVersion != version {
			_t.Fatalf("unexpected negotiated version: %x", negotiatedVersion)
		}
	}
	WaitTCPTLSPeers(_t, server, 0)
}

// TestTCPTLSRejectsUntrustedExpiredAndWrongNameは未信頼・期限切れ・名前不一致の証明書を拒否し、失敗接続のセッションが登録されないことを確認する。
func TestTCPTLSRejectsUntrustedExpiredAndWrongName(_t *testing.T) {
	valid := NewTCPTLSFixture(_t, false)
	expired := NewTCPTLSFixture(_t, true)
	for _, scenario := range []string{"untrusted", "expired", "wrong-name"} {
		_t.Run(scenario, func(_t *testing.T) {
			fixture := valid
			if scenario == "expired" {
				fixture = expired
			}
			config := DefaultTCPConfig()
			config.TLSConfig = fixture.serverConfig
			lobby, server, address := StartTCPTLSTest(_t, config)
			clientConfig := &tls.Config{MinVersion: tls.VersionTLS12, RootCAs: fixture.roots, ServerName: "lobby.test"}
			if scenario == "untrusted" {
				clientConfig.RootCAs = x509.NewCertPool()
			}
			if scenario == "wrong-name" {
				clientConfig.ServerName = "other.test"
			}
			connection, err := tls.DialWithDialer(&net.Dialer{Timeout: time.Second}, "tcp4", address, clientConfig)
			if connection != nil {
				connection.Close()
			}
			if err == nil {
				_t.Fatal("invalid server certificate accepted")
			}
			switch scenario {
			case "untrusted":
				var rejection x509.UnknownAuthorityError
				if !errors.As(err, &rejection) {
					_t.Fatalf("expected unknown authority: %v", err)
				}
			case "expired":
				var rejection x509.CertificateInvalidError
				if !errors.As(err, &rejection) {
					_t.Fatalf("expected certificate expiry: %v", err)
				}
				if rejection.Reason != x509.Expired {
					_t.Fatal("certificate was not rejected for expiry")
				}
			case "wrong-name":
				var rejection x509.HostnameError
				if !errors.As(err, &rejection) {
					_t.Fatalf("expected target-name mismatch: %v", err)
				}
			}
			WaitTCPTLSPeers(_t, server, 0)
			lobby.mu.Lock()
			defer lobby.mu.Unlock()
			if len(lobby.sessions) != 0 {
				_t.Fatal("failed handshake registered a lobby player")
			}
		})
	}
}

// TestTCPTLSHandshakeTimeoutAndPlaintextRejectionはTLS未確立の無通信・平文接続を閉じ、Pingやロビー通知を送信しないことを確認する。
func TestTCPTLSHandshakeTimeoutAndPlaintextRejection(_t *testing.T) {
	fixture := NewTCPTLSFixture(_t, false)
	for _, scenario := range []string{"silent", "plaintext"} {
		_t.Run(scenario, func(_t *testing.T) {
			config := DefaultTCPConfig()
			config.TLSConfig = fixture.serverConfig
			config.TLSHandshakeTimeout = 150 * time.Millisecond
			config.PingInterval = 10 * time.Millisecond
			reasons := make(chan string, 1)
			config.Logf = func(_format string, _values ...any) { reasons <- fmt.Sprintf(_format, _values...) }
			lobby, server, address := StartTCPTLSTest(_t, config)
			connection, err := net.DialTimeout("tcp4", address, time.Second)
			if err != nil {
				_t.Fatal(err)
			}
			defer connection.Close()
			started := time.Now()
			if scenario == "plaintext" {
				if _, err := connection.Write(TCPPacket(TCP_JOIN, 1, TCPString("must-not-join"))); err != nil {
					_t.Fatal(err)
				}
			}
			connection.SetReadDeadline(time.Now().Add(2 * time.Second))
			data, readError := io.ReadAll(connection)
			if readError != nil {
				if timeout, isNetworkError := readError.(net.Error); isNetworkError {
					if timeout.Timeout() {
						_t.Fatal("handshake connection was not closed")
					}
				}
			}
			if len(data) != 0 {
				_t.Fatal("application data was sent before TLS establishment")
			}
			if scenario == "silent" {
				if time.Since(started) < 100*time.Millisecond {
					_t.Fatal("silent connection did not wait for its separate TLS deadline")
				}
				if reason := <-reasons; !strings.Contains(reason, "TLS handshake timeout") {
					_t.Fatal(reason)
				}
			}
			WaitTCPTLSPeers(_t, server, 0)
			lobby.mu.Lock()
			defer lobby.mu.Unlock()
			if len(lobby.sessions) != 0 {
				_t.Fatal("unestablished connection registered a player")
			}
		})
	}
}

// TestTCPTLSCloseCancelsIncompleteHandshakesはTLS確立待ちの接続を複数保持した状態でCloseし、期限を待たず接続とgoroutineを回収することを確認する。
func TestTCPTLSCloseCancelsIncompleteHandshakes(_t *testing.T) {
	fixture := NewTCPTLSFixture(_t, false)
	config := DefaultTCPConfig()
	config.TLSConfig = fixture.serverConfig
	config.TLSHandshakeTimeout = 30 * time.Second
	_, server, address := StartTCPTLSTest(_t, config)
	var connections []net.Conn
	for index := 0; index < 8; index++ {
		connection, err := net.DialTimeout("tcp4", address, time.Second)
		if err != nil {
			_t.Fatal(err)
		}
		_t.Cleanup(func() { connection.Close() })
		connections = append(connections, connection)
	}
	WaitTCPTLSPeers(_t, server, len(connections))
	done := make(chan struct{})
	go func() {
		server.Close()
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(2 * time.Second):
		_t.Fatal("Close left handshake goroutines or descriptors active")
	}
	WaitTCPTLSPeers(_t, server, 0)
	for _, connection := range connections {
		connection.SetReadDeadline(time.Now().Add(time.Second))
		var one [1]byte
		if _, err := connection.Read(one[:]); err == nil {
			_t.Fatal("canceled TLS connection remained usable")
		} else if timeout, isNetworkError := err.(net.Error); isNetworkError {
			if timeout.Timeout() {
				_t.Fatal("canceled TLS connection was not closed")
			}
		}
	}
}

// TestTCPTLSFramesReadyChatAndReconnectは実TLS上で分割・結合フレーム、Ready、保存付きチャットと再接続時の重複排除を確認する。
func TestTCPTLSFramesReadyChatAndReconnect(_t *testing.T) {
	fixture := NewTCPTLSFixture(_t, false)
	config := DefaultTCPConfig()
	config.TLSConfig = fixture.serverConfig
	journalPath := filepath.Join(_t.TempDir(), "chat.jsonl")
	store, err := OpenTCPChatStore(journalPath)
	if err != nil {
		_t.Fatal(err)
	}

	_t.Cleanup(func() { store.Close() })
	config.ChatStore = store

	lobby, server, address := StartTCPTLSTest(_t, config)
	first := DialTCPTLSTest(_t, address, fixture)
	first.Join(_t, lobby, "first")
	second := DialTCPTLSTest(_t, address, fixture)
	// JOINと次のコマンドを結合し、さらに3 bytes目で分割して別TLSレコードへ送る。
	combined := append(TCPPacket(TCP_JOIN, 1, TCPString("second")), TCPPacket(TCP_SET_READY, 2, []byte{0})...)
	for _, fragment := range [][]byte{combined[:3], combined[3:]} {
		if _, err := second.conn.Write(fragment); err != nil {
			_t.Fatal(err)
		}
	}
	second.Until(_t, TCP_SNAPSHOT, 1)
	second.Until(_t, TCP_READY_RESULT, 2)
	second.next = 2
	if !first.Ready(_t, 1) {
		_t.Fatal("TLS Ready rejected")
	}
	if !first.Ready(_t, 0) {
		_t.Fatal("TLS Ready cancellation rejected")
	}
	messageID := strings.Repeat("b", 32)
	request := first.Send(_t, TCP_CHAT_SEND, TCPString(messageID), TCPString("TLS保存テスト"))
	first.Until(_t, TCP_CHAT_MESSAGE, 0)
	ReadUntilWithoutChat(_t, first, TCP_CHAT_ACK, request)
	second.Until(_t, TCP_CHAT_MESSAGE, 0)
	request = first.Send(_t, TCP_CHAT_SEND, TCPString(messageID), TCPString("TLS保存テスト"))
	ReadUntilWithoutChat(_t, first, TCP_CHAT_ACK, request)
	marker := second.Send(_t, TCP_SET_READY, []byte{0})
	ReadUntilWithoutChat(_t, second, TCP_READY_RESULT, marker)
	first.conn.Close()
	WaitTCPTLSPeers(_t, server, 1)
	reconnected := DialTCPTLSTest(_t, address, fixture)
	reconnected.Join(_t, lobby, "first")
	request = reconnected.Send(_t, TCP_CHAT_SEND, TCPString(messageID), TCPString("TLS保存テスト"))
	ReadUntilWithoutChat(_t, reconnected, TCP_CHAT_ACK, request)
	data, err := os.ReadFile(journalPath)
	if err != nil {
		_t.Fatal(err)
	}
	if strings.Count(string(data), "\n") != 1 {
		_t.Fatal("TLS retry or reconnect duplicated the journal")
	}
}
