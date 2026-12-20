package server

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

func trafficFixture(t *testing.T, now time.Time, events int) (*Server, adminCommand) {
	t.Helper()
	s := adminFixture(t)
	s.managed = true
	if !s.handleControl("lobby-prepare match-1 1 2 60000 30000 15000") {
		t.Fatal("prepare")
	}
	c := adminCommand{operation: "traffic-start", traffic: trafficConfig{strings.Repeat("c", 32), s.admin.instance, "match-1", 5, events}}
	if result := s.trafficAdmin(c, now); result.code != 200 {
		t.Fatal(result)
	}
	return s, c
}

func trafficPacket(t *testing.T, kind protocol.PacketType, payload string) []byte {
	t.Helper()
	packet, err := protocol.EncodePacket(protocol.Packet{Type: kind, Ack: 32769, Payload: []byte(payload)})
	if err != nil {
		t.Fatal(err)
	}
	return packet
}

func TestTrafficAccountingPrivacyLimitsAndImmutableReply(t *testing.T) {
	now := time.Now()
	s, _ := trafficFixture(t, now, 3)
	secret := "SECRET-ticket-name-chat-192.0.2.1"
	packet := trafficPacket(t, protocol.Chat, secret)
	v4 := &net.UDPAddr{IP: net.IPv4(192, 0, 2, 1), Port: 43210}
	v6 := &net.UDPAddr{IP: net.ParseIP("2001:db8::1"), Port: 12345}
	s.recordTraffic(packet, v4, false, len(packet), nil, now.Add(time.Millisecond))
	s.recordTraffic(packet, v6, true, len(packet), nil, now.Add(2*time.Millisecond))
	s.recordTraffic(packet, v4, true, 0, errors.New("SECRET-socket-error"), now.Add(3*time.Millisecond))
	first := s.trafficReply(now.Add(3 * time.Millisecond)).reply.Traffic
	if first.RX.Packets != 1 || first.RX.UDPBytes != uint64(len(packet)) || first.RX.IPUDPEstimatedBytes != uint64(len(packet)+28) {
		t.Fatalf("RX: %+v", first.RX)
	}
	if first.TX.Packets != 1 || first.TX.IPUDPEstimatedBytes != uint64(len(packet)+48) || first.SendErrors != 1 || len(first.ByType) != 2 {
		t.Fatalf("TX/error: %+v", first)
	}
	if first.Events[0].Outcome != "socket_received" || first.Events[1].Outcome != "socket_sent" || first.Events[2].Outcome != "socket_error" || first.Events[2].Bytes != len(packet) || first.Events[0].ReliableAck != 32769 {
		t.Fatal("event metadata", first.Events)
	}
	for i := 0; i < 10; i++ {
		s.recordTraffic(packet, v4, false, len(packet), nil, now.Add(4*time.Millisecond))
	}
	second := s.trafficReply(now.Add(4 * time.Millisecond)).reply.Traffic
	if len(second.Events) != 3 || second.DroppedEvents != 10 || second.RX.Packets != 11 {
		t.Fatal("event cap stopped aggregates", second)
	}
	second.Events[0].Bytes = 0
	second.ByType[0].Packets = 0
	if first.Events[0].Bytes == 0 || s.traffic.record.Events[0].Bytes == 0 || first.RX.Packets != 1 || s.traffic.types[0][protocol.Chat].Packets != 11 {
		t.Fatal("snapshot aliases mutable game state")
	}
	encoded, err := json.Marshal(s.trafficReply(now).reply)
	if err != nil {
		t.Fatal(err)
	}
	for _, forbidden := range []string{secret, "SECRET", "192.0.2.1", "2001:db8", "43210", "payload", "address", "ticket", "name", "chat"} {
		if bytes.Contains(encoded, []byte(forbidden)) {
			t.Fatalf("private value/field leaked: %s", forbidden)
		}
	}
}

func TestTrafficHeaderMatchesProtocolFramingWithoutRetainingPayload(t *testing.T) {
	for kind := 0; kind < 256; kind++ {
		for _, length := range []int{0, 1, 4, 5, 6, 1205, 1206, 65000} {
			data := make([]byte, length)
			if length > 0 {
				data[0] = byte(kind)
			}
			if length >= 5 {
				binary.BigEndian.PutUint16(data[1:3], uint16(length-5))
				binary.BigEndian.PutUint16(data[3:5], 4567)
			}
			_, decodeErr := protocol.DecodePacket(data)
			got, valid, ack := trafficHeader(data)
			if valid != (decodeErr == nil) || (valid && (got != kind || ack != 4567)) || (!valid && ack != 0) {
				t.Fatalf("kind=%d length=%d metadata=%d,%v,%d decode=%v", kind, length, got, valid, ack, decodeErr)
			}
			if length < 5 && got != 256 {
				t.Fatal("short packet classified")
			}
		}
	}
	badLength := []byte{byte(protocol.Chat), 0, 1, 255, 255}
	if kind, valid, ack := trafficHeader(badLength); kind != int(protocol.Chat) || valid || ack != 0 {
		t.Fatal("malformed length")
	}
}

func TestTrafficDurationAndShutdown(t *testing.T) {
	now := time.Now()
	s, _ := trafficFixture(t, now, 5)
	p := trafficPacket(t, protocol.Ping, "")
	s.recordTraffic(p, nil, false, len(p), nil, now.Add(5*time.Second-time.Nanosecond))
	s.recordTraffic(p, nil, false, len(p), nil, now.Add(5*time.Second))
	r := s.trafficReply(now.Add(time.Hour)).reply.Traffic
	if r.Status != "completed" || r.Reason != "duration_limit" || r.ElapsedMS != 5000 || r.RX.Packets != 1 || !r.EndedAt.Equal(now.Add(5*time.Second)) {
		t.Fatal(r)
	}
	s.finishTraffic("stopped", now.Add(time.Hour))
	if s.traffic.record.Reason != "duration_limit" {
		t.Fatal("completion overwritten")
	}
	s, _ = trafficFixture(t, time.Now(), 5)
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if err := s.Run(ctx, s.connection); err != nil {
		t.Fatal(err)
	}
	if s.traffic.record.Reason != "worker_shutdown" || s.traffic.record.Status != "completed" {
		t.Fatal("shutdown record missing")
	}
}

func TestTrafficIDsScopeResetAndHistoryBounds(t *testing.T) {
	now := time.Now()
	s, start := trafficFixture(t, now, 5)
	initial := s.traffic
	if s.trafficAdmin(start, now.Add(time.Second)).code != 200 || s.traffic != initial {
		t.Fatal("retry restarted capture")
	}
	changed := start
	changed.traffic.MaxEvents++
	if s.trafficAdmin(changed, now).code != 409 {
		t.Fatal("reused id changed config")
	}
	changed = start
	changed.traffic.CaptureID = strings.Repeat("d", 32)
	if s.trafficAdmin(changed, now).code != 409 {
		t.Fatal("overlapping capture")
	}
	stop := start
	stop.operation = "traffic-stop"
	stop.traffic.MatchID = "wrong-match"
	if s.trafficAdmin(stop, now).code != 409 {
		t.Fatal("stale match stop")
	}
	stop.traffic.MatchID = start.traffic.MatchID
	stop.traffic.InstanceID = strings.Repeat("f", 32)
	if s.trafficAdmin(stop, now).code != 409 {
		t.Fatal("stale instance stop")
	}
	if !s.handleControl("lobby-reset") {
		t.Fatal("reset failed")
	}
	if s.traffic.record.Status != "completed" || s.traffic.record.Reason != "match_reset" {
		t.Fatal("reset did not finish capture")
	}
	if s.trafficAdmin(start, now).code != 200 || s.traffic != initial {
		t.Fatal("reset retry restarted capture")
	}
	stop.traffic.InstanceID = start.traffic.InstanceID
	if s.trafficAdmin(stop, now).code != 200 || s.traffic.record.Reason != "match_reset" {
		t.Fatal("idempotent stop after reset")
	}
	if s.trafficAdmin(adminCommand{operation: "traffic-get", id: start.traffic.CaptureID}, now).code != 200 {
		t.Fatal("reset discarded record")
	}
	if s.trafficAdmin(changed, now).code != 409 {
		t.Fatal("started outside assigned match")
	}
	if !s.handleControl("lobby-prepare match-2 1 2 60000 30000 15000") {
		t.Fatal("reuse prepare")
	}
	changed.traffic.MatchID = "match-2"
	if s.trafficAdmin(changed, now).code != 200 {
		t.Fatal("new generation start")
	}
	if s.trafficAdmin(start, now).code != 409 || s.trafficAdmin(stop, now).code != 404 {
		t.Fatal("old capture mutated newer capture")
	}
	s.finishTraffic("stopped", now)
	for i := 0; i < trafficMaxSeen-2; i++ {
		changed.traffic.CaptureID = fmt.Sprintf("%032x", i)
		if s.trafficAdmin(changed, now).code != 200 {
			t.Fatal("history filled early", i)
		}
		s.finishTraffic("stopped", now)
	}
	changed.traffic.CaptureID = strings.Repeat("e", 32)
	if s.trafficAdmin(changed, now).code != 503 || len(s.trafficSeen) != trafficMaxSeen {
		t.Fatal("unbounded replay history")
	}
}

func TestTrafficStrictAdminParsing(t *testing.T) {
	good := `{"capture_id":"cccccccccccccccccccccccccccccccc","instance_id":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","match_id":"match-1","duration_seconds":5,"max_events":512}`
	tests := []struct {
		method, path, body string
		code               int
	}{
		{"POST", "/v1/traffic/start", good, 0},
		{"GET", "/v1/traffic/" + strings.Repeat("c", 32), "", 0},
		{"GET", "/v1/traffic/start", good, 405},
		{"POST", "/v1/traffic/" + strings.Repeat("c", 32), "", 405},
		{"GET", "/v1/traffic/../etc/passwd", "", 400},
		{"GET", "/v1/traffic/" + strings.Repeat("c", 32) + "?", "", 400},
		{"POST", "/v1/traffic/start", strings.Replace(good, `"max_events":512`, `"max_events":513`, 1), 400},
		{"POST", "/v1/traffic/start", strings.Replace(good, `"max_events":512`, `"max_events":0`, 1), 400},
		{"POST", "/v1/traffic/start", strings.Replace(good, `"duration_seconds":5`, `"duration_seconds":301`, 1), 400},
		{"POST", "/v1/traffic/start", strings.Replace(good, `"duration_seconds":5`, `"duration_seconds":0`, 1), 400},
		{"POST", "/v1/traffic/start", strings.Replace(good, `"duration_seconds":5`, `"duration_seconds":1.5`, 1), 400},
		{"POST", "/v1/traffic/start", strings.Replace(good, `"duration_seconds":5`, `"duration_seconds":null`, 1), 400},
		{"POST", "/v1/traffic/start", strings.Replace(good, `"max_events":512`, `"max_events":512,"max_events":512`, 1), 400},
		{"POST", "/v1/traffic/start", strings.Replace(good, `"max_events":512`, `"max_events":512,"path":"/etc/passwd"`, 1), 400},
		{"POST", "/v1/traffic/start", strings.Replace(good, "match-1", "../bad", 1), 400},
		{"POST", "/v1/traffic/start", good + "{}", 400},
		{"POST", "/v1/traffic/start", strings.Repeat(" ", 4097), 413},
		{"POST", "/v1/traffic/stop", good, 400},
	}
	for i, test := range tests {
		r := httptest.NewRequest(test.method, test.path, strings.NewReader(test.body))
		r.Header.Set("Content-Type", "application/json")
		_, result, ok := parseAdminCommand(httptest.NewRecorder(), r)
		if ok != (test.code == 0) || (!ok && result.code != test.code) {
			t.Fatalf("case %d: ok=%v code=%d", i, ok, result.code)
		}
	}
}

func TestTrafficRecordEncodedBoundWithMaximumCounters(t *testing.T) {
	now := time.Now()
	s, _ := trafficFixture(t, now, trafficMaxEvents)
	r := &s.traffic.record
	r.MatchID = strings.Repeat("x", 64)
	r.DurationSeconds = 300
	r.ElapsedMS = math.MaxUint64
	r.RX, r.TX = trafficTotals{math.MaxUint64, math.MaxUint64, math.MaxUint64}, trafficTotals{math.MaxUint64, math.MaxUint64, math.MaxUint64}
	r.SendErrors, r.DroppedEvents = math.MaxUint64, math.MaxUint64
	for i := 0; i < trafficMaxEvents; i++ {
		r.Events = append(r.Events, trafficEvent{math.MaxUint64, "rx", 256, 65536, false, math.MaxUint16, "socket_received"})
	}
	for kind := 0; kind <= 256; kind++ {
		data := []byte{byte(kind), 0, 0, 0, 0}
		typeID, _, _ := trafficHeader(data)
		for dir := 0; dir < 2; dir++ {
			s.traffic.types[dir][typeID] = trafficTotals{math.MaxUint64, math.MaxUint64, 0}
		}
	}
	s.finishTraffic("worker_shutdown", now)
	body, err := json.Marshal(s.trafficReply(now).reply)
	if err != nil || len(body) > 128*1024 {
		t.Fatalf("record exceeds hard bound: %d, %v", len(body), err)
	}
	t.Logf("maximal-width record including admin envelope: %d bytes", len(body))
}

func TestTrafficBatchFallbackAndSendErrors(t *testing.T) {
	s, _ := trafficFixture(t, time.Now(), 20)
	client, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer client.Close()
	peer := &session{id: 2, addresses: map[string]*net.UDPAddr{"client": client.LocalAddr().(*net.UDPAddr)}}
	s.inDeliveryTick = true
	s.batchWriter = func(packets []outboundDatagram) (int, error) {
		_, err := s.connection.WriteToUDP(packets[0].data, packets[0].address)
		if err != nil {
			return 0, err
		}
		return 1, errors.New("injected partial batch")
	}
	for i := 0; i < 3; i++ {
		if err := s.send(peer, protocol.QuantizedSnapshot, []byte{byte(i)}); err != nil {
			t.Fatal(err)
		}
	}
	if err := s.flushDatagrams(); err != nil {
		t.Fatal(err)
	}
	if s.traffic.record.TX.Packets != 3 || s.traffic.record.TX.UDPBytes != 18 || len(s.traffic.record.Events) != 3 || s.traffic.record.SendErrors != 0 {
		t.Fatal("batch/fallback double count", s.traffic.record)
	}
	s.connection.Close()
	if err := s.send(peer, protocol.Ping, nil); !errors.Is(err, net.ErrClosed) {
		t.Fatal(err)
	}
	if s.traffic.record.TX.Packets != 3 || s.traffic.record.SendErrors != 1 || s.traffic.record.Events[3].Outcome != "socket_error" {
		t.Fatal("send error inflated successful traffic")
	}
}

func TestTrafficUnadmittedVersionReject(t *testing.T) {
	s, _ := trafficFixture(t, time.Now(), 5)
	client, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer client.Close()
	address := client.LocalAddr().(*net.UDPAddr)
	payload := make([]byte, 11)
	for i := 0; i < 3; i++ {
		if err := s.rejectVersion(address, payload, time.Now()); err != nil {
			t.Fatal(err)
		}
	}
	if s.traffic.record.TX.Packets != 2 || s.traffic.record.TX.UDPBytes != 32 || len(s.traffic.record.Events) != 2 || s.traffic.record.Events[0].Type != int(protocol.Reject) {
		t.Fatal("reject traffic missing or rate-limited reply counted", s.traffic.record)
	}
}

func TestTrafficHTTPAuthenticationBeforeCaptureQueue(t *testing.T) {
	s, _, _ := testServer(t)
	endpoint, err := s.StartAdmin("127.0.0.1:0", strings.Repeat("a", 64))
	if err != nil {
		t.Fatal(err)
	}
	defer endpoint.Close()
	for _, test := range []struct {
		auth, peer, origin string
		code               int
	}{
		{"", "127.0.0.1:1234", "", 401},
		{"Bearer " + strings.Repeat("a", 64), "127.0.0.1:1234", "https://evil.example", 403},
		{"Bearer " + strings.Repeat("a", 64), "192.0.2.1:1234", "", 403},
	} {
		r := httptest.NewRequest("POST", "http://"+endpoint.Address()+"/v1/traffic/start", strings.NewReader(`{}`))
		r.Header.Set("Authorization", test.auth)
		r.Header.Set("Origin", test.origin)
		r.Header.Set("Content-Type", "application/json")
		r.RemoteAddr = test.peer
		w := httptest.NewRecorder()
		endpoint.handle(w, r)
		if w.Code != test.code || len(endpoint.requests) != 0 || s.traffic != nil {
			t.Fatalf("capture guard: %d", w.Code)
		}
	}
}

func TestTrafficHTTPFullUDPReceiveAndStop(t *testing.T) {
	s, client, _ := testServer(t)
	s.EnableLobby(make(chan string), io.Discard)
	if !s.handleControl("lobby-prepare match-1 1 2 60000 30000 15000") {
		t.Fatal("prepare")
	}
	admin, err := s.StartAdmin("127.0.0.1:0", strings.Repeat("a", 64))
	if err != nil {
		t.Fatal(err)
	}
	defer admin.Close()
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- s.Run(ctx, s.connection) }()
	defer func() {
		cancel()
		if err := <-done; err != nil {
			t.Error(err)
		}
	}()
	httpClient := &http.Client{Timeout: 3 * time.Second, Transport: &http.Transport{Proxy: nil}}
	defer httpClient.CloseIdleConnections()
	call := func(method, path string, body any) adminReply {
		t.Helper()
		raw, _ := json.Marshal(body)
		r, _ := http.NewRequest(method, "http://"+admin.Address()+path, bytes.NewReader(raw))
		r.Header.Set("Authorization", "Bearer "+strings.Repeat("a", 64))
		r.Header.Set("Content-Type", "application/json")
		resp, err := httpClient.Do(r)
		if err != nil {
			t.Fatal(err)
		}
		defer resp.Body.Close()
		var reply adminReply
		if err := json.NewDecoder(resp.Body).Decode(&reply); err != nil {
			t.Fatal(err)
		}
		if resp.StatusCode != 200 {
			t.Fatalf("admin %d: %+v", resp.StatusCode, reply)
		}
		return reply
	}
	id := strings.Repeat("c", 32)
	config := trafficConfig{id, admin.instance, "match-1", 5, 10}
	if call("POST", "/v1/traffic/start", config).Traffic.Status != "running" {
		t.Fatal("start")
	}
	large := make([]byte, 65000)
	large[0] = byte(protocol.Chat)
	packets := [][]byte{large, {1, 2, 3}, trafficPacket(t, protocol.Chat, "never-save-this-secret")}
	var expected uint64
	for _, packet := range packets {
		if _, err := client.WriteToUDP(packet, s.connection.LocalAddr().(*net.UDPAddr)); err != nil {
			t.Fatal(err)
		}
		expected += uint64(len(packet))
	}
	var record *trafficRecord
	deadline := time.Now().Add(time.Second)
	for {
		record = call("GET", "/v1/traffic/"+id, nil).Traffic
		if record.RX.Packets == 3 || time.Now().After(deadline) {
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	if record.RX.Packets != 3 || record.RX.UDPBytes != expected || record.RX.IPUDPEstimatedBytes != expected+3*28 {
		t.Fatalf("full RX datagrams lost/truncated: %+v", record)
	}
	if record.Events[0].Bytes != 65000 || record.Events[0].ValidHeader || record.Events[1].Type != 256 || !record.Events[2].ValidHeader {
		t.Fatal("framing metadata", record.Events)
	}
	stop := map[string]string{"capture_id": id, "instance_id": admin.instance, "match_id": "match-1"}
	completed := call("POST", "/v1/traffic/stop", stop).Traffic
	if completed.Status != "completed" || completed.Reason != "stopped" {
		t.Fatal(completed)
	}
	if call("GET", "/v1/traffic/"+id, nil).Traffic.RX.UDPBytes != expected {
		t.Fatal("completed record missing")
	}
}

func TestTrafficStdinAdminContract(t *testing.T) {
	s, _ := trafficFixture(t, time.Now(), 5)
	var output bytes.Buffer
	s.controlOutput = &output
	request, _ := json.Marshal(struct {
		Method, Path string
		Body         []byte
	}{"GET", "/v1/traffic/" + s.traffic.record.CaptureID, nil})
	if !s.handleControl("lobby-admin " + strings.Repeat("a", 32) + " " + base64.RawStdEncoding.EncodeToString(request)) {
		t.Fatal("control rejected")
	}
	parts := strings.Fields(output.String())
	if len(parts) != 5 || parts[3] != "200" {
		t.Fatal("control response", output.String())
	}
	raw, err := base64.RawStdEncoding.DecodeString(parts[4])
	if err != nil {
		t.Fatal(err)
	}
	var reply adminReply
	if json.Unmarshal(raw, &reply) != nil || reply.Traffic == nil || reply.Traffic.CaptureID != s.traffic.record.CaptureID {
		t.Fatal("traffic omitted from stdin response")
	}
}

func BenchmarkTrafficRecord(b *testing.B) {
	data, _ := protocol.EncodePacket(protocol.Packet{Type: protocol.QuantizedSnapshot, Payload: make([]byte, 1000)})
	address := &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)}
	now := time.Now()
	for _, enabled := range []bool{false, true} {
		b.Run(fmt.Sprintf("enabled=%v", enabled), func(b *testing.B) {
			s := &Server{}
			if enabled {
				s.traffic = &trafficRecorder{record: trafficRecord{trafficConfig: trafficConfig{MaxEvents: 512}, Status: "running", Events: make([]trafficEvent, 0, 512)}, started: now, deadline: now.Add(time.Hour)}
			}
			b.ReportAllocs()
			b.ResetTimer()
			for i := 0; i < b.N; i++ {
				s.recordTraffic(data, address, false, len(data), nil, now)
			}
		})
	}
}

func BenchmarkTrafficSendAccounting(b *testing.B) {
	data, _ := protocol.EncodePacket(protocol.Packet{Type: protocol.QuantizedSnapshot, Payload: make([]byte, 1000)})
	address := &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)}
	now := time.Now()
	s := &Server{traffic: &trafficRecorder{record: trafficRecord{trafficConfig: trafficConfig{MaxEvents: 512}, Status: "running", Events: make([]trafficEvent, 0, 512)}, started: now, deadline: now.Add(time.Hour)}}
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		s.recordTraffic(data, address, true, len(data), nil, time.Now())
	}
}
