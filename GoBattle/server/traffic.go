// Bounded UDP accounting owned exclusively by the game goroutine. Payloads,
// addresses, player identifiers and decoded application values are never retained.
package server

import (
	"encoding/binary"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"strings"
	"time"

	"hkframework/battle/protocol"
)

const (
	trafficMaxEvents   = 512
	trafficMaxSeconds  = 300
	trafficMaxSeen     = 128
	trafficUnknownType = 256
)

type trafficConfig struct {
	CaptureID       string `json:"capture_id"`
	InstanceID      string `json:"instance_id"`
	MatchID         string `json:"match_id"`
	DurationSeconds int    `json:"duration_seconds"`
	MaxEvents       int    `json:"max_events"`
}

type trafficTotals struct {
	Packets             uint64 `json:"packets"`
	UDPBytes            uint64 `json:"udp_bytes"`
	IPUDPEstimatedBytes uint64 `json:"ip_udp_estimated_bytes"`
}

type trafficTypeTotals struct {
	Direction string `json:"direction"`
	Type      int    `json:"type"`
	Packets   uint64 `json:"packets"`
	UDPBytes  uint64 `json:"udp_bytes"`
}

type trafficEvent struct {
	AtMS        uint64 `json:"at_ms"`
	Direction   string `json:"direction"`
	Type        int    `json:"type"`
	Bytes       int    `json:"bytes"`
	ValidHeader bool   `json:"valid_header"`
	ReliableAck uint16 `json:"reliable_ack"`
	Outcome     string `json:"outcome"`
}

// ValidHeader describes framing only, never authentication or game admission.
// UDPBytes is the socket UDP payload; IP estimates add 28 (IPv4) or 48 (IPv6)
// per successful datagram, excluding options, fragmentation and link overhead.
// TX success means the socket accepted a datagram, not remote reception.
type trafficRecord struct {
	trafficConfig
	Status        string              `json:"status"`
	Reason        string              `json:"reason"`
	StartedAt     time.Time           `json:"started_at"`
	EndedAt       *time.Time          `json:"ended_at,omitempty"`
	ElapsedMS     uint64              `json:"elapsed_ms"`
	RX            trafficTotals       `json:"rx"`
	TX            trafficTotals       `json:"tx"`
	SendErrors    uint64              `json:"send_errors"`
	DroppedEvents uint64              `json:"dropped_events"`
	ByType        []trafficTypeTotals `json:"by_type"`
	Events        []trafficEvent      `json:"events"`
}

type trafficRecorder struct {
	record   trafficRecord
	started  time.Time // includes monotonic time; only UTC wall time is exported
	deadline time.Time
	types    [2][257]trafficTotals
}

func parseTrafficCommand(w http.ResponseWriter, r *http.Request, command *adminCommand) (adminResult, bool) {
	if r.URL.RawQuery != "" || r.URL.ForceQuery {
		return adminError(400, "query rejected"), false
	}
	path := strings.TrimPrefix(r.URL.Path, "/v1/traffic/")
	if path != "start" && path != "stop" {
		if r.Method != http.MethodGet {
			return adminError(405, "GET required"), false
		}
		if !adminHex(path, 32) {
			return adminError(400, "invalid capture_id"), false
		}
		command.operation, command.id = "traffic-get", path
		return adminResult{}, true
	}
	if r.Method != http.MethodPost {
		return adminError(405, "POST required"), false
	}
	if r.Header.Get("Content-Type") != "application/json" {
		return adminError(415, "application/json required"), false
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 4096))
	if err != nil {
		return adminError(413, "request body exceeds limit"), false
	}
	fields, err := readJSONObject(body)
	if err != nil {
		return adminError(400, "invalid request JSON"), false
	}
	keys := []string{"capture_id", "instance_id", "match_id"}
	if path == "start" {
		keys = append(keys, "duration_seconds", "max_events")
	}
	if len(fields) != len(keys) {
		return adminError(400, "unknown or missing request fields"), false
	}
	for _, key := range keys {
		value, ok := fields[key]
		if !ok || string(value) == "null" {
			return adminError(400, "unknown, null or missing request fields"), false
		}
	}
	if json.Unmarshal(body, &command.traffic) != nil {
		return adminError(400, "invalid request types"), false
	}
	c := command.traffic
	if !adminHex(c.CaptureID, 32) || !adminHex(c.InstanceID, 32) || !identifier(c.MatchID) {
		return adminError(400, "invalid capture, instance or match identity"), false
	}
	if path == "start" && (c.DurationSeconds < 1 || c.DurationSeconds > trafficMaxSeconds || c.MaxEvents < 1 || c.MaxEvents > trafficMaxEvents) {
		return adminError(400, "duration_seconds must be 1..300 and max_events 1..512"), false
	}
	command.operation, command.id = "traffic-"+path, c.CaptureID
	return adminResult{}, true
}

func (server *Server) trafficAdmin(command adminCommand, now time.Time) adminResult {
	server.expireTraffic(now)
	c := command.traffic
	if command.operation == "traffic-get" {
		if server.traffic == nil || server.traffic.record.CaptureID != command.id {
			return adminError(404, "capture record not retained")
		}
		return server.trafficReply(now)
	}
	if server.admin == nil || c.InstanceID != server.admin.instance {
		return adminError(409, "stale worker instance")
	}
	if command.operation == "traffic-stop" {
		if server.traffic == nil || server.traffic.record.CaptureID != c.CaptureID {
			return adminError(404, "capture record not retained")
		}
		if server.traffic.record.InstanceID != c.InstanceID || server.traffic.record.MatchID != c.MatchID {
			return adminError(409, "capture scope mismatch")
		}
		server.finishTraffic("stopped", now)
		return server.trafficReply(now)
	}
	if previous, ok := server.trafficSeen[c.CaptureID]; ok {
		if previous != c {
			return adminError(409, "capture_id reused with different configuration")
		}
		if server.traffic == nil || server.traffic.record.CaptureID != c.CaptureID {
			return adminError(409, "capture already completed and no longer retained")
		}
		return server.trafficReply(now)
	}
	if !server.managed || !server.admission.active || server.admission.matchID != c.MatchID {
		return adminError(409, "capture requires the current managed match")
	}
	if server.traffic != nil && server.traffic.record.Status == "running" {
		return adminError(409, "another capture is active")
	}
	if len(server.trafficSeen) >= trafficMaxSeen {
		return adminError(503, "capture identity history exhausted; worker restart required")
	}
	if server.trafficSeen == nil {
		server.trafficSeen = make(map[string]trafficConfig)
	}
	server.trafficSeen[c.CaptureID] = c
	server.traffic = &trafficRecorder{
		record: trafficRecord{trafficConfig: c, Status: "running", Reason: "running", StartedAt: now.UTC(),
			Events: make([]trafficEvent, 0, c.MaxEvents)},
		started: now, deadline: now.Add(time.Duration(c.DurationSeconds) * time.Second),
	}
	return server.trafficReply(now)
}

func (server *Server) trafficReply(now time.Time) adminResult {
	r := server.traffic
	result := r.record
	if result.Status == "running" {
		result.ElapsedMS = r.elapsed(now)
	}
	// HTTP encodes outside the game goroutine. Never expose mutable backing arrays.
	result.Events = append(make([]trafficEvent, 0, len(r.record.Events)), r.record.Events...)
	result.ByType = make([]trafficTypeTotals, 0)
	for direction, buckets := range r.types {
		for kind, total := range buckets {
			if total.Packets > 0 {
				label := "rx"
				if direction == 1 {
					label = "tx"
				}
				result.ByType = append(result.ByType, trafficTypeTotals{label, kind, total.Packets, total.UDPBytes})
			}
		}
	}
	return adminResult{code: 200, reply: adminReply{Status: result.Status, Traffic: &result}}
}

func (r *trafficRecorder) elapsed(now time.Time) uint64 {
	if now.Before(r.started) {
		return 0
	}
	return uint64(now.Sub(r.started) / time.Millisecond)
}

func (server *Server) expireTraffic(now time.Time) {
	r := server.traffic
	if r != nil && r.record.Status == "running" && !now.Before(r.deadline) {
		server.finishTraffic("duration_limit", r.deadline)
	}
}

func (server *Server) finishTraffic(reason string, now time.Time) {
	r := server.traffic
	if r == nil || r.record.Status != "running" {
		return
	}
	if !now.Before(r.deadline) {
		now, reason = r.deadline, "duration_limit"
	}
	ended := now.UTC()
	r.record.Status, r.record.Reason = "completed", reason
	r.record.EndedAt, r.record.ElapsedMS = &ended, r.elapsed(now)
}

// Only known outer packet types are exposed. Reliable payload subentries, chat,
// admission tickets, names and addresses are deliberately not decoded or copied.
func trafficHeader(data []byte) (kind int, valid bool, ack uint16) {
	if len(data) < protocol.HeaderSize {
		return trafficUnknownType, false, 0
	}
	switch protocol.PacketType(data[0]) {
	case protocol.Handshake, protocol.HandshakeAck, protocol.Reject, protocol.PlayerCommand,
		protocol.TransformSnapshot, protocol.WorldSnapshot, protocol.ProjectileSpawn,
		protocol.ProjectileImpact, protocol.DamageApplied, protocol.PlayerKilled,
		protocol.ShotTrace, protocol.Ping, protocol.Pong, protocol.Reliable, protocol.Disconnect,
		protocol.RuntimeSettings, protocol.ReliableAck, protocol.Chat, protocol.CombatEvents,
		protocol.QuantizedSnapshot, protocol.EntityDefinitions, protocol.PlayerMetadata, protocol.PlayerIdentity,
		protocol.QuantizedShotTrace, protocol.SnapshotBaselineRequest, protocol.SnapshotEvents, protocol.MatchModeStatus:
		kind = int(data[0])
	default:
		return trafficUnknownType, false, 0
	}
	length := int(binary.BigEndian.Uint16(data[1:3]))
	if length > protocol.MaxPayload || len(data) != protocol.HeaderSize+length {
		return kind, false, 0
	}
	return kind, true, binary.BigEndian.Uint16(data[3:5])
}

func (server *Server) recordTraffic(data []byte, address *net.UDPAddr, sent bool, size int, err error, now time.Time) {
	r := server.traffic
	if r == nil || r.record.Status != "running" {
		return
	}
	server.expireTraffic(now)
	if r.record.Status != "running" {
		return
	}
	kind, valid, ack := trafficHeader(data)
	direction, outcome, index := "rx", "socket_received", 0
	total := &r.record.RX
	if sent {
		direction, outcome, index, total = "tx", "socket_sent", 1, &r.record.TX
	}
	if err != nil {
		// Failed sends retain attempted length in the event but never inflate successful bytes.
		r.record.SendErrors++
		outcome, size = "socket_error", len(data)
	} else {
		total.Packets++
		total.UDPBytes += uint64(size)
		overhead := uint64(28)
		if address != nil && address.IP.To4() == nil {
			overhead = 48
		}
		total.IPUDPEstimatedBytes += uint64(size) + overhead
		bucket := &r.types[index][kind]
		bucket.Packets++
		bucket.UDPBytes += uint64(size)
	}
	if len(r.record.Events) == r.record.MaxEvents {
		r.record.DroppedEvents++
		return
	}
	r.record.Events = append(r.record.Events, trafficEvent{r.elapsed(now), direction, kind, size, valid, ack, outcome})
}
