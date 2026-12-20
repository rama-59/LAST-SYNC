// PROXY ヘッダーからの接続元アドレスの取得を担当するファイル。

package lobby

import (
	"errors"
	"io"
	"net"
	"strconv"
	"strings"
	"time"
)

// readProxySourceは専用loopback接続の先頭に必須のPROXY v1行だけを受理する。
// 1 byteずつ読むことで後続のロビーフレームを先読みせず、長さと期限を制限する。
func readProxySource(connection net.Conn) (string, error) {
	return readProxySourceBefore(connection, time.Time{})
}

// readProxySourceBefore はローカルのプロキシが付けた PROXY ヘッダーを読み、本当の接続元アドレスを返す。
func readProxySourceBefore(connection net.Conn, joinDeadline time.Time) (string, error) {
	failure := errors.New("invalid trusted proxy header")
	// 接続元の自己申告を信頼できるよう、ローカルのプロキシ経由に限定する。
	host, _, err := net.SplitHostPort(connection.RemoteAddr().String())
	if err != nil || host != "127.0.0.1" {
		return "", failure
	}
	// ヘッダー待ちの上限と参加期限のうち、早い方を読み取り期限に使う。
	deadline := time.Now().Add(2 * time.Second)
	if !joinDeadline.IsZero() {
		if joinDeadline.Before(deadline) {
			deadline = joinDeadline
		}
	}
	if err = connection.SetReadDeadline(deadline); err != nil {
		return "", failure
	}
	defer connection.SetReadDeadline(time.Time{})
	line := make([]byte, 0, 108)
	var single [1]byte
	for len(line) < 108 {
		if _, err = io.ReadFull(connection, single[:]); err != nil {
			return "", failure
		}
		line = append(line, single[0])
		if single[0] == '\n' {
			break
		}
	}
	if !strings.HasSuffix(string(line), "\r\n") {
		return "", failure
	}
	// 行全体の形式を確認してから、アドレスとポートを解釈する。
	parts := strings.Split(strings.TrimSuffix(string(line), "\r\n"), " ")
	if len(parts) != 6 || parts[0] != "PROXY" {
		return "", failure
	}
	if parts[1] != "TCP4" && parts[1] != "TCP6" {
		return "", failure
	}
	for _, value := range parts[2:4] {
		ip := net.ParseIP(value)
		if ip == nil || ip.IsUnspecified() || ip.IsMulticast() {
			return "", failure
		}
		if (parts[1] == "TCP4") != (ip.To4() != nil) {
			return "", failure
		}
	}
	for _, value := range parts[4:6] {
		port, parseErr := strconv.Atoi(value)
		if parseErr != nil || port < 1 || port > 65535 || strconv.Itoa(port) != value {
			return "", failure
		}
	}
	return net.JoinHostPort(net.ParseIP(parts[2]).String(), parts[4]), nil
}
