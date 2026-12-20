package lobby

import (
	"bytes"
	"encoding/csv"
	"encoding/json"
	"io"
	"net/http"
	"strconv"
	"strings"
	"time"
)

func (a *AdminEndpoint) handleCaptures(w http.ResponseWriter, r *http.Request) bool {
	if r.URL.Path != "/v1/captures" && !strings.HasPrefix(r.URL.Path, "/v1/captures/") {
		return false
	}
	a.lobby.mu.Lock()
	s := a.lobby.traffic
	a.lobby.mu.Unlock()
	if s == nil {
		adminFailure(w, 503, "traffic spool not configured on this lobby")
		return true
	}
	s.mu.Lock()
	failed := s.failed
	s.mu.Unlock()
	if failed {
		adminFailure(w, 503, "traffic storage unavailable; inspect retained files")
		return true
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	if r.Method == "GET" {
		if r.URL.Path == "/v1/captures" {
			json.NewEncoder(w).Encode(map[string]any{"captures": s.list()})
			return true
		}
		parts := strings.Split(strings.TrimPrefix(r.URL.Path, "/v1/captures/"), "/")
		if !hexToken(parts[0], 32) {
			adminFailure(w, 400, "invalid capture ID")
			return true
		}
		rec, ok := s.snapshot(parts[0])
		if !ok {
			adminFailure(w, 404, "capture not retained")
			return true
		}
		if len(parts) == 1 {
			json.NewEncoder(w).Encode(rec)
			return true
		}
		if len(parts) != 3 || parts[1] != "download" || (parts[2] != "json" && parts[2] != "csv") {
			adminFailure(w, 404, "unknown capture operation")
			return true
		}
		if rec.Report == nil || rec.Status != "saved" && rec.Status != "interrupted" {
			adminFailure(w, 409, "stop capture before download; no retained report yet")
			return true
		}
		var data []byte
		if parts[2] == "json" {
			data, _ = json.Marshal(rec)
			w.Header().Set("Content-Type", "application/json")
		} else {
			data = captureCSV(rec)
			w.Header().Set("Content-Type", "text/csv; charset=utf-8")
		}
		if len(data) > trafficMaxReportBytes {
			adminFailure(w, 413, "download exceeds capture limit")
			return true
		}
		w.Header().Set("Content-Disposition", `attachment; filename="traffic-`+parts[0]+`.`+parts[2]+`"`)
		w.Header().Set("Content-Length", strconv.Itoa(len(data)))
		_, _ = w.Write(data)
		return true
	}
	if r.Method != "POST" {
		adminFailure(w, 405, "GET or POST required")
		return true
	}
	if r.Header.Get("Content-Type") != "application/json" {
		adminFailure(w, 415, "application/json required")
		return true
	}
	data, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 4096))
	if err != nil {
		adminFailure(w, 413, "body too large")
		return true
	}
	if r.URL.Path == "/v1/captures/stop" {
		var req struct {
			ID string `json:"capture_id"`
		}
		if networkJSON(data, &req) != nil || !hexToken(req.ID, 32) {
			adminFailure(w, 400, "invalid capture ID")
			return true
		}
		rec, code := s.stopCapture(req.ID)
		if code != 200 {
			adminFailure(w, code, rec.Error)
		} else {
			json.NewEncoder(w).Encode(rec)
		}
		return true
	}
	if r.URL.Path != "/v1/captures/start" {
		adminFailure(w, 404, "unknown capture operation")
		return true
	}
	var req captureRequest
	if networkJSON(data, &req) != nil || !req.valid() {
		adminFailure(w, 400, "invalid capture duration, limit or target")
		return true
	}
	// Resolve repeated start IDs without selecting a now-finished match.
	if old, ok := s.snapshot(req.ID); ok {
		if old.Request != req {
			adminFailure(w, 409, "capture ID conflict")
		} else {
			json.NewEncoder(w).Encode(old)
		}
		return true
	}
	a.lobby.mu.Lock()
	m := a.lobby.matches[req.Match]
	var worker Worker
	if m != nil && m.worker != nil && workerVMID(m.worker) == req.VM {
		worker = m.worker
	}
	a.lobby.mu.Unlock()
	if worker == nil {
		adminFailure(w, 409, "selected VM or match unavailable")
		return true
	}
	rec, code := s.begin(req, worker)
	if code != 200 && code != 202 {
		adminFailure(w, code, rec.Error)
	} else {
		w.WriteHeader(code)
		json.NewEncoder(w).Encode(rec)
	}
	return true
}
func captureCSV(rec captureRecord) []byte {
	var buf bytes.Buffer
	w := csv.NewWriter(&buf)
	_ = w.Write([]string{"record_kind", "capture_id", "at_ms", "direction", "type", "udp_bytes", "packets", "ip_udp_estimated_bytes", "valid_header", "reliable_ack", "outcome", "collection_status", "send_errors", "dropped_events", "started_at", "ended_at", "elapsed_ms", "completion_reason", "collection_error"})
	write := func(row []string) {
		for len(row) < 19 {
			row = append(row, "")
		}
		_ = w.Write(row)
	}
	n := func(v uint64) string { return strconv.FormatUint(v, 10) }
	ended := ""
	if rec.Report.Ended != nil {
		ended = rec.Report.Ended.UTC().Format(time.RFC3339Nano)
	}
	write([]string{"capture", rec.Request.ID, "", "", "", "", "", "", "", "", "", rec.Status, n(rec.Report.SendErrors), n(rec.Report.Dropped), rec.Report.Started.UTC().Format(time.RFC3339Nano), ended, n(rec.Report.Elapsed), rec.Report.Reason, rec.Error})
	for _, v := range []struct {
		direction string
		counts    trafficCount
	}{{"rx", rec.Report.RX}, {"tx", rec.Report.TX}} {
		write([]string{"summary", rec.Request.ID, "", v.direction, "", n(v.counts.Bytes), n(v.counts.Packets), n(v.counts.Estimated), "", "", "", rec.Status})
	}
	for _, v := range rec.Report.Types {
		write([]string{"type", rec.Request.ID, "", v.Direction, strconv.Itoa(int(v.Type)), n(v.Bytes), n(v.Packets), "", "", "", "", rec.Status})
	}
	for _, v := range rec.Report.Events {
		write([]string{"packet", rec.Request.ID, n(v.At), v.Direction, strconv.Itoa(int(v.Type)), strconv.Itoa(v.Bytes), "1", "", strconv.FormatBool(v.Valid), strconv.Itoa(int(v.Ack)), v.Outcome, rec.Status})
	}
	w.Flush()
	return buf.Bytes()
}
