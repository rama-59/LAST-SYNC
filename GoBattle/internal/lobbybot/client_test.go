package lobbybot

import (
	"context"
	"fmt"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

func scriptedSession(t *testing.T, script func(net.Conn)) *session {
	t.Helper()
	client, server := net.Pipe()
	done := make(chan struct{})
	go func() {
		defer close(done)
		defer server.Close()
		_ = server.SetDeadline(time.Now().Add(3 * time.Second))
		script(server)
	}()
	s := &session{peer: newPeer(client), name: "bot", release: func() {}}
	t.Cleanup(func() {
		s.peer.close()
		select {
		case <-done:
		case <-time.After(4 * time.Second):
			t.Error("script did not finish")
		}
	})
	return s
}
func receive(t *testing.T, c net.Conn) frame {
	t.Helper()
	f, err := readFrame(c)
	if err != nil {
		t.Error("script read:", err)
	}
	return f
}
func transmit(t *testing.T, c net.Conn, f frame) {
	t.Helper()
	if err := writeFrame(c, f); err != nil {
		t.Error("script write:", err)
	}
}
func joinScript(t *testing.T, c net.Conn) {
	f := receive(t, c)
	if f.opcode != opJoin || f.request != 1 {
		t.Error("missing correlated JOIN")
	}
	transmit(t, c, snapshotFrame(f.request, "bot", "idle"))
}

func TestMatchBeforeReadyAndTransfer(t *testing.T) {
	var reports atomic.Int32
	s := scriptedSession(t, func(c net.Conn) {
		joinScript(t, c)
		ready := receive(t, c)
		if ready.opcode != opReady {
			t.Error("missing Ready")
		}
		transmit(t, c, frame{opMatch, 0, wireString(assignmentState())})
		transmit(t, c, snapshotFrame(0, "bot", assignmentState())) // Duplicate pushes are idempotent.
		transmit(t, c, frame{opPing, 0, []byte{0, 0, 0, 7}})
		pong := receive(t, c)
		if pong.opcode != opPong || pong.request != 0 || len(pong.payload) != 4 || pong.payload[3] != 7 {
			t.Error("invalid PONG")
		}
		transmit(t, c, readyFrame(ready.request, "preparing"))
		success := receive(t, c)
		if success.opcode != opSucceeded || success.request != 3 {
			t.Error("invalid transfer report")
		}
		reports.Add(1)
		transmit(t, c, snapshotFrame(success.request, "bot", strings.Replace(assignmentState(), "assigned", "playing", 1)))
		if _, err := readFrame(c); err == nil {
			t.Error("LEAVE or another request sent after successful transfer")
		}
	})
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	if err := s.prepare(ctx); err != nil {
		t.Fatal(err)
	}
	if err := s.joined(ctx); err != nil {
		t.Fatal(err)
	}
	s.close()
	s.close()
	if reports.Load() != 1 || !s.transferred {
		t.Fatal("transfer not completed once")
	}
}

func TestScopedReadyUsesExplicitMatchAndRejectsOtherAssignment(t *testing.T) {
	for _, wrong := range []bool{false, true} {
		t.Run(fmt.Sprint(wrong), func(t *testing.T) {
			// 入場先の照合が終わるまでは本番のロビーと同様に接続を維持する。
			// 応答直後の EOF が先に処理されると、割り当てと無関係な切断を検証してしまう。
			checked := make(chan struct{})
			defer close(checked)
			s := scriptedSession(t, func(c net.Conn) {
				joinScript(t, c)
				ready := receive(t, c)
				d := decoder{data: ready.payload}
				match := d.text()
				if ready.opcode != opReadyMatch || match != "match-1" || !d.done() {
					t.Error("scoped Ready wire mismatch")
				}
				assigned := assignmentState()
				if wrong {
					assigned = strings.Replace(assigned, "match-1", "other", 1)
				}
				transmit(t, c, frame{opMatch, 0, wireString(assigned)})
				if !wrong {
					transmit(t, c, readyFrame(ready.request, "preparing"))
				}
				<-checked
			})
			s.targetMatch = "match-1"
			ctx, cancel := context.WithTimeout(context.Background(), time.Second)
			defer cancel()
			err := s.prepare(ctx)
			if (err != nil) != wrong {
				t.Fatalf("target check err=%v wrong=%v", err, wrong)
			}
			if wrong {
				if !strings.Contains(err.Error(), "unexpected target match") {
					t.Fatalf("wrong assignment rejected for unexpected reason: %v", err)
				}
			}
		})
	}
}

func TestRejectedWrongDuplicateAndChangedResponses(t *testing.T) {
	for _, kind := range []string{"wrong-id", "duplicate-id", "wrong-opcode", "changed-ticket", "rejected", "identity", "trailing"} {
		t.Run(kind, func(t *testing.T) {
			s := scriptedSession(t, func(c net.Conn) {
				f := receive(t, c)
				switch kind {
				case "wrong-id":
					transmit(t, c, snapshotFrame(99, "bot", "idle"))
					return
				case "wrong-opcode":
					transmit(t, c, readyFrame(f.request, "idle"))
					return
				case "identity":
					transmit(t, c, snapshotFrame(f.request, "not-bot", "idle"))
					return
				case "trailing":
					f = snapshotFrame(f.request, "bot", "idle")
					f.payload = append(f.payload, 0)
					transmit(t, c, f)
					return
				}
				transmit(t, c, snapshotFrame(f.request, "bot", "idle"))
				ready := receive(t, c)
				switch kind {
				case "duplicate-id":
					transmit(t, c, snapshotFrame(1, "bot", "idle"))
				case "rejected":
					transmit(t, c, frame{opError, ready.request, wireString("private-secret")})
				case "changed-ticket":
					transmit(t, c, frame{opMatch, 0, wireString(assignmentState())})
					transmit(t, c, frame{opMatch, 0, wireString(strings.Replace(assignmentState(), "01020304", "11111111", 1))})
				}
			})
			ctx, cancel := context.WithTimeout(context.Background(), time.Second)
			defer cancel()
			if err := s.prepare(ctx); err == nil || strings.Contains(err.Error(), "private-secret") {
				t.Fatal("invalid response accepted or leaked")
			}
		})
	}
}

func TestPreparationTimeoutCancellationAndCleanup(t *testing.T) {
	for _, assigned := range []bool{false, true} {
		t.Run(map[bool]string{false: "queued", true: "assigned"}[assigned], func(t *testing.T) {
			var failed, leave atomic.Int32
			leaveSeen := make(chan struct{})
			s := scriptedSession(t, func(c net.Conn) {
				joinScript(t, c)
				ready := receive(t, c)
				if assigned {
					transmit(t, c, frame{opMatch, 0, wireString(assignmentState())})
					transmit(t, c, readyFrame(ready.request, "assigned"+strings.TrimPrefix(assignmentState(), "assigned")))
				} else {
					transmit(t, c, readyFrame(ready.request, "queued"))
				}
				for {
					f, err := readFrame(c)
					if err != nil {
						return
					}
					switch f.opcode {
					case opFailed:
						failed.Add(1)
						transmit(t, c, snapshotFrame(f.request, "bot", "idle"))
					case opLeave:
						leave.Add(1)
						close(leaveSeen)
						return
					default:
						t.Error("unexpected cleanup opcode")
						return
					}
				}
			})
			ctx, cancel := context.WithTimeout(context.Background(), 40*time.Millisecond)
			defer cancel()
			err := s.prepare(ctx)
			if assigned && err != nil {
				t.Fatal(err)
			}
			if !assigned && err == nil {
				t.Fatal("queued preparation did not time out")
			}
			cancel()
			s.close()
			s.close()
			select {
			case <-s.peer.done:
			case <-time.After(time.Second):
				t.Fatal("reader leaked")
			}
			select {
			case <-leaveSeen:
			case <-time.After(time.Second):
				t.Fatal("server did not process leave")
			}
			if leave.Load() != 1 || assigned && failed.Load() != 1 || !assigned && failed.Load() != 0 {
				t.Fatalf("cleanup mismatch failed=%d leave=%d", failed.Load(), leave.Load())
			}
		})
	}
}
func TestCancelledPreparationDoesNotWaitForServer(t *testing.T) {
	s := scriptedSession(t, func(c net.Conn) { _, _ = readFrame(c); _, _ = c.Read(make([]byte, 1)) })
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	start := time.Now()
	if err := s.prepare(ctx); err == nil {
		t.Fatal("cancelled prepare succeeded")
	}
	if time.Since(start) > 100*time.Millisecond {
		t.Fatal("cancellation delayed")
	}
}
func TestTLSVerificationCannotBeDisabled(t *testing.T) {
	server := httptest.NewTLSServer(http.HandlerFunc(func(http.ResponseWriter, *http.Request) {}))
	defer server.Close()
	ep, err := parseEndpoint("tls://"+strings.TrimPrefix(server.URL, "https://"), "")
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	conn, err := dial(ctx, ep)
	if conn != nil {
		conn.Close()
	}
	if err == nil {
		t.Fatal("untrusted TLS certificate accepted")
	}
}
