package lobbybot

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"io"
	"strings"
	"testing"
)

func snapshotFrame(id uint32, name, state string) frame {
	payload := append(wireString("1"), wireString(name)...)
	payload = append(payload, make([]byte, 8)...)
	payload = append(payload, wireString(state)...)
	payload = append(payload, wireString("")...)
	return frame{opSnapshot, id, payload}
}
func readyFrame(id uint32, state string) frame {
	payload := append([]byte{1}, wireString(state)...)
	return frame{opReadyResult, id, append(payload, wireString("")...)}
}
func assignmentState() string {
	return "assigned 127.0.0.1 27015 0102030405060708090a0b0c0d0e0f10 match-1"
}
func TestFrameBoundsAndFragmentation(t *testing.T) {
	for _, length := range []uint32{0, 4, 4097, ^uint32(0)} {
		var b bytes.Buffer
		_ = binary.Write(&b, binary.BigEndian, length)
		if _, err := readFrame(&b); err == nil {
			t.Fatalf("accepted length %d", length)
		}
	}
	original := frame{opJoin, 42, wireString("bot")}
	var b bytes.Buffer
	if err := writeFrame(&b, original); err != nil {
		t.Fatal(err)
	}
	raw := append([]byte(nil), b.Bytes()...)
	got, err := readFrame(&oneByteReader{data: raw})
	if err != nil || got.opcode != original.opcode || got.request != 42 || !bytes.Equal(got.payload, original.payload) {
		t.Fatal("fragmented roundtrip failed", err)
	}
	for n := 0; n < len(raw); n++ {
		if _, err := readFrame(bytes.NewReader(raw[:n])); err == nil {
			t.Fatalf("accepted truncated frame %d", n)
		}
	}
	if err := writeFrame(io.Discard, frame{payload: make([]byte, maxFrame)}); err == nil {
		t.Fatal("oversized write accepted")
	}
	var short chunkWriter
	if err := writeFrame(&short, original); err != nil || !bytes.Equal(short.data, raw) {
		t.Fatal("short write handling", err)
	}
	if err := writeFrame(zeroWriter{}, original); err == nil {
		t.Fatal("zero write accepted")
	}
}

type oneByteReader struct{ data []byte }

func (r *oneByteReader) Read(p []byte) (int, error) {
	if len(r.data) == 0 {
		return 0, io.EOF
	}
	p[0] = r.data[0]
	r.data = r.data[1:]
	return 1, nil
}

type chunkWriter struct{ data []byte }

func (w *chunkWriter) Write(p []byte) (int, error) {
	n := min(2, len(p))
	w.data = append(w.data, p[:n]...)
	return n, nil
}

type zeroWriter struct{}

func (zeroWriter) Write([]byte) (int, error) { return 0, nil }

func TestAssignmentAndMalformedEvents(t *testing.T) {
	phase, a, err := parseState(assignmentState())
	if err != nil || phase != "assigned" || a.address != "127.0.0.1:27015" || hex.EncodeToString(a.ticket[:]) != "0102030405060708090a0b0c0d0e0f10" {
		t.Fatal("valid assignment rejected", err)
	}
	for _, state := range []string{"assigned", strings.Replace(assignmentState(), "27015", "0", 1), strings.Replace(assignmentState(), "27015", "65536", 1), strings.Replace(assignmentState(), "0102030405060708090a0b0c0d0e0f10", strings.Repeat("0", 32), 1), strings.Replace(assignmentState(), "0102030405060708090a0b0c0d0e0f10", strings.Repeat("A", 32), 1), assignmentState() + " extra", strings.Replace(assignmentState(), "match-1", "bad/match", 1)} {
		if _, _, err := parseState(state); err == nil {
			t.Fatalf("malformed assignment accepted")
		}
	}
	valid := snapshotFrame(1, "bot", "idle")
	for n := 0; n < len(valid.payload); n++ {
		f := valid
		f.payload = f.payload[:n]
		if _, err := parseEvent(f); err == nil {
			t.Fatalf("truncated snapshot accepted at %d", n)
		}
	}
	valid.payload = append(valid.payload, 0)
	if _, err := parseEvent(valid); err == nil {
		t.Fatal("trailing data accepted")
	}
	for _, f := range []frame{{opcode: 255}, {opcode: opPing, payload: []byte{1}}, {opcode: opMatch, payload: wireString("playing" + strings.TrimPrefix(assignmentState(), "assigned"))}, {opcode: opReadyResult, payload: []byte{2}}} {
		if _, err := parseEvent(f); err == nil {
			t.Fatal("malformed event accepted")
		}
	}
	secret := "private-ticket-or-session"
	for _, f := range []frame{{opcode: opError, payload: wireString(secret)}, {opcode: opMatch, payload: wireString(secret)}} {
		_, err := parseEvent(f)
		if err == nil || strings.Contains(err.Error(), secret) {
			t.Fatal("received content leaked")
		}
	}
}

func TestEndpointRestrictions(t *testing.T) {
	for _, url := range []string{"", "203.0.113.22:8081", "http://127.0.0.1:8081", "tcp://localhost:8081", "tcp://192.0.2.1:8081", "tls://user:secret@example.test:8081", "tls://example.test:8081/path", "tls://example.test:8081?token=secret", "tls://example.test:0"} {
		if _, err := parseEndpoint(url, ""); err == nil {
			t.Fatalf("accepted unsafe endpoint %q", url)
		}
	}
	for _, url := range []string{"tcp://127.0.0.1:8081", "tcp://[::1]:8081", "tls://example.test:8081"} {
		if _, err := parseEndpoint(url, ""); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := parseEndpoint("tcp://127.0.0.1:8081", "192.0.2.1:8081"); err == nil {
		t.Fatal("plaintext override accepted")
	}
	ep, err := parseEndpoint("tls://example.test:8081", "127.0.0.1:18081")
	if err != nil || ep.identity != "example.test" || ep.address != "127.0.0.1:18081" || !ep.secure {
		t.Fatal("TLS identity overridden", err)
	}
}
