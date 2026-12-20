// Package webcontrol is a browser boundary, not a public reverse proxy to admin.
package webcontrol

import (
	"errors"
	"net"
	"net/url"
	"strconv"
	"strings"
)

type Config struct {
	Listen, Origin, Upstream, UpstreamHost string
	AdminToken, OperatorToken, ViewerToken string
	Label, LobbyURL                        string
	LobbyConnectAddress                    string
	BattleHost                             string
	MapDirectory                           string
	MaxBots                                int
	EnableTerminal                         bool
	TerminalToken, TerminalDirectory       string
}

func loopbackAddress(address string) bool {
	h, p, err := net.SplitHostPort(address)
	n, e := strconv.Atoi(p)
	return err == nil && e == nil && h == "127.0.0.1" && n > 0 && n <= 65535 && strconv.Itoa(n) == p
}
func hexID(s string, n int) bool {
	if len(s) != n {
		return false
	}
	for _, c := range s {
		if !(c >= '0' && c <= '9' || c >= 'a' && c <= 'f') {
			return false
		}
	}
	return true
}
func identifier(s string) bool {
	if len(s) == 0 || len(s) > 64 {
		return false
	}
	for _, c := range s {
		if !(c >= '0' && c <= '9' || c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c == '-' || c == '_') {
			return false
		}
	}
	return true
}
func (c Config) validate() error {
	u, err := url.Parse(c.Origin)
	if err != nil || u.Host == "" || u.User != nil || u.Path != "" || u.RawQuery != "" || u.ForceQuery || u.Fragment != "" || (u.Scheme != "https" && !(u.Scheme == "http" && loopbackAddress(u.Host))) {
		return errors.New("origin must be https://trusted-vpn-host or http://127.0.0.1:port")
	}
	if !loopbackAddress(c.Listen) || !loopbackAddress(c.Upstream) || !loopbackAddress(c.UpstreamHost) || c.Listen == c.Upstream {
		return errors.New("web listener and admin upstream require separate literal IPv4 loopback ports")
	}
	if !hexID(c.AdminToken, 64) || !hexID(c.OperatorToken, 64) || c.AdminToken == c.OperatorToken || (c.ViewerToken != "" && (!hexID(c.ViewerToken, 64) || c.ViewerToken == c.OperatorToken || c.ViewerToken == c.AdminToken)) {
		return errors.New("separate 64 lowercase hex admin/operator credentials required; optional viewer credential must also differ")
	}
	if c.MaxBots < 1 || c.MaxBots > 100 || len(c.Label) == 0 || len(c.Label) > 96 {
		return errors.New("label and bot ceiling 1..100 required")
	}
	if c.LobbyURL != "" {
		if c.LobbyConnectAddress != "" && !loopbackAddress(c.LobbyConnectAddress) {
			return errors.New("optional bot TLS dial override must be literal loopback")
		}
		b, err := url.Parse(c.LobbyURL)
		if err != nil || b.User != nil || b.Path != "" || b.RawQuery != "" || b.ForceQuery || b.Fragment != "" || (b.Scheme != "tls" && !(b.Scheme == "tcp" && loopbackAddress(b.Host))) {
			return errors.New("bot lobby must use TLS, or literal loopback TCP")
		}
		h, p, err := net.SplitHostPort(b.Host)
		n, e := strconv.Atoi(p)
		if err != nil || h == "" || e != nil || n < 1 || n > 65535 {
			return errors.New("invalid bot lobby address")
		}
	}
	if c.LobbyURL == "" && (c.LobbyConnectAddress != "" || c.BattleHost != "") {
		return errors.New("bot route overrides require lobby URL")
	}
	if c.BattleHost != "" && (strings.ContainsAny(c.BattleHost, "\x00/\\@?#[] \t\r\n") ||
		(strings.Contains(c.BattleHost, ":") && net.ParseIP(c.BattleHost) == nil)) {
		return errors.New("bot battle host must be a host without a port")
	}
	if c.EnableTerminal {
		if !hexID(c.TerminalToken, 64) || c.TerminalToken == c.AdminToken || c.TerminalToken == c.OperatorToken || c.TerminalToken == c.ViewerToken {
			return errors.New("terminal requires a distinct 64 hex credential")
		}
		if err := terminalSupported(c.TerminalDirectory); err != nil {
			return err
		}
	}
	return nil
}
