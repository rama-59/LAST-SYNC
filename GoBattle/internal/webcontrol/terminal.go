package webcontrol

import (
	"context"
	"crypto/subtle"
	"errors"
	"log"
	"net/http"
	"strings"
	"sync"
	"time"

	"golang.org/x/net/websocket"
)

type terminalManager struct {
	mu     sync.Mutex
	owner  string
	cancel context.CancelFunc
	closed bool
	done   chan struct{}
}

func (t *terminalManager) stopOwner(owner string) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.owner == owner && t.cancel != nil {
		t.cancel()
	}
}
func (t *terminalManager) close(ctx context.Context) error {
	t.mu.Lock()
	t.closed = true
	if t.cancel == nil {
		t.mu.Unlock()
		return nil
	}
	t.cancel()
	done := t.done
	t.mu.Unlock()
	select {
	case <-done:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	}
}

func (s *Server) handleTerminal(w http.ResponseWriter, r *http.Request, sess session) {
	if !s.cfg.EnableTerminal {
		fail(w, 503, "terminal disabled (Linux non-root service only)")
		return
	}
	if sess.role != "terminal" {
		fail(w, 403, "separate terminal permission required")
		return
	}
	if r.URL.Path != "/api/terminal" || r.Method != "GET" {
		fail(w, 404, "unknown terminal operation")
		return
	}
	// A browser cannot attach arbitrary WS headers. Bind its subprotocol nonce to
	// this authenticated cookie session; credentials never appear in the URL.
	protocols := strings.Split(r.Header.Get("Sec-WebSocket-Protocol"), ",")
	if r.Header.Get("Origin") != s.cfg.Origin || len(protocols) != 2 || strings.TrimSpace(protocols[0]) != "hk-terminal-v1" || subtle.ConstantTimeCompare([]byte(strings.TrimSpace(protocols[1])), []byte(sess.csrf)) != 1 {
		fail(w, 403, "terminal Origin and session nonce required")
		return
	}
	wsServer := websocket.Server{Handshake: func(c *websocket.Config, req *http.Request) error {
		if req.Header.Get("Origin") != s.cfg.Origin {
			return errors.New("invalid Origin")
		}
		c.Protocol = []string{"hk-terminal-v1"}
		return nil
	}, Handler: func(ws *websocket.Conn) { s.serveTerminal(ws, r, sess) }}
	wsServer.ServeHTTP(w, r)
}
func (s *Server) serveTerminal(ws *websocket.Conn, r *http.Request, sess session) {
	defer ws.Close()
	_ = ws.SetDeadline(time.Time{})
	ws.MaxPayloadBytes = 8192
	cookie, _ := r.Cookie(cookieName)
	deadline := time.Now().Add(10 * time.Minute)
	if sess.expires.Before(deadline) {
		deadline = sess.expires
	}
	ctx, cancel := context.WithDeadline(context.Background(), deadline)
	defer cancel()
	s.terminal.mu.Lock()
	if s.terminal.closed || s.terminal.cancel != nil {
		s.terminal.mu.Unlock()
		_ = websocket.JSON.Send(ws, map[string]string{"type": "error", "data": "Another terminal is open. Close it first."})
		return
	}
	s.terminal.owner, s.terminal.cancel = cookie.Value, cancel
	s.terminal.done = make(chan struct{})
	s.terminal.mu.Unlock()
	defer func() {
		s.terminal.mu.Lock()
		s.terminal.owner = ""
		s.terminal.cancel = nil
		close(s.terminal.done)
		s.terminal.mu.Unlock()
	}()
	shell, err := openShell(s.cfg.TerminalDirectory)
	if err != nil {
		_ = websocket.JSON.Send(ws, map[string]string{"type": "error", "data": "PTY unavailable; verify non-root Linux service permissions."})
		return
	}
	id := randomID(16)
	started := time.Now()
	log.Printf("web terminal start id=%s uid=%d", id, shell.uid())
	defer func() {
		shell.close()
		log.Printf("web terminal stop id=%s seconds=%d", id, int(time.Since(started).Seconds()))
	}()
	if websocket.JSON.Send(ws, map[string]any{"type": "ready", "host": s.bots.host, "deadline": deadline}) != nil {
		return
	}
	// Closing the socket interrupts Receive; closing the PTY interrupts output.
	finished := make(chan struct{})
	go func() {
		select {
		case <-ctx.Done():
			_ = ws.Close()
			shell.close() // also interrupts a PTY input write blocked by a child
		case <-finished:
		}
	}()
	defer close(finished)
	go func() {
		buffer := make([]byte, 4096)
		for {
			n, err := shell.read(buffer)
			if n > 0 {
				_ = ws.SetWriteDeadline(time.Now().Add(5 * time.Second))
				if websocket.JSON.Send(ws, map[string]any{"type": "output", "data": buffer[:n]}) != nil {
					cancel()
					return
				}
			}
			if err != nil {
				cancel()
				return
			}
		}
	}()
	for {
		_ = ws.SetReadDeadline(time.Now().Add(2 * time.Minute))
		var message struct {
			Type    string `json:"type"`
			Data    string `json:"data"`
			Columns uint16 `json:"cols"`
			Rows    uint16 `json:"rows"`
		}
		if websocket.JSON.Receive(ws, &message) != nil {
			return
		}
		switch message.Type {
		case "input":
			if len(message.Data) > 4096 || shell.write([]byte(message.Data)) != nil {
				return
			}
		case "resize":
			if message.Columns < 20 || message.Columns > 240 || message.Rows < 5 || message.Rows > 80 {
				return
			}
			if shell.resize(message.Columns, message.Rows) != nil {
				return
			}
		default:
			return
		}
	}
}
