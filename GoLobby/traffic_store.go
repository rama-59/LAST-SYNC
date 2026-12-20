package lobby

import (
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

const trafficMaxReportBytes = 128 * 1024
const trafficMaxCaptures = 32

type trafficCount struct {
	Packets   uint64 `json:"packets"`
	Bytes     uint64 `json:"udp_bytes"`
	Estimated uint64 `json:"ip_udp_estimated_bytes"`
}
type trafficType struct {
	Direction string `json:"direction"`
	Type      uint16 `json:"type"`
	Packets   uint64 `json:"packets"`
	Bytes     uint64 `json:"udp_bytes"`
}
type trafficEvent struct {
	At        uint64 `json:"at_ms"`
	Direction string `json:"direction"`
	Type      uint16 `json:"type"`
	Bytes     int    `json:"bytes"`
	Valid     bool   `json:"valid_header"`
	Ack       uint16 `json:"reliable_ack"`
	Outcome   string `json:"outcome"`
}
type trafficReport struct {
	ID         string         `json:"capture_id"`
	Instance   string         `json:"instance_id"`
	Match      string         `json:"match_id"`
	Status     string         `json:"status"`
	Reason     string         `json:"reason"`
	Started    time.Time      `json:"started_at"`
	Ended      *time.Time     `json:"ended_at,omitempty"`
	Elapsed    uint64         `json:"elapsed_ms"`
	Duration   int            `json:"duration_seconds"`
	MaxEvents  int            `json:"max_events"`
	RX         trafficCount   `json:"rx"`
	TX         trafficCount   `json:"tx"`
	SendErrors uint64         `json:"send_errors"`
	Dropped    uint64         `json:"dropped_events"`
	Types      []trafficType  `json:"by_type"`
	Events     []trafficEvent `json:"events"`
}
type captureRequest struct {
	ID        string `json:"capture_id"`
	VM        string `json:"vm_id"`
	Match     string `json:"match_id"`
	Duration  int    `json:"duration_seconds"`
	MaxEvents int    `json:"max_events"`
}

func (r captureRequest) valid() bool {
	return hexToken(r.ID, 32) && identifier(r.VM) && identifier(r.Match) && r.Duration >= 1 && r.Duration <= 300 && r.MaxEvents >= 1 && r.MaxEvents <= 512
}

type captureRecord struct {
	Request captureRequest `json:"request"`
	Status  string         `json:"collection_status"`
	Error   string         `json:"collection_error,omitempty"`
	Report  *trafficReport `json:"report,omitempty"`
}

func validTrafficReport(r *trafficReport, req captureRequest, instance string) bool {
	if r == nil || r.ID != req.ID || r.Match != req.Match || !hexToken(r.Instance, 32) || instance != "" && r.Instance != instance || r.Duration != req.Duration || r.MaxEvents != req.MaxEvents || r.Elapsed > 315000 || len(r.Events) > req.MaxEvents || len(r.Types) > 514 || r.Started.IsZero() {
		return false
	}
	if r.Status != "running" && r.Status != "completed" {
		return false
	}
	switch r.Reason {
	case "running", "stopped", "duration_limit", "match_reset", "worker_shutdown":
	default:
		return false
	}
	if r.Status == "completed" && (r.Ended == nil || r.Ended.Before(r.Started) || r.Reason == "running") || r.Status == "running" && (r.Ended != nil || r.Reason != "running") {
		return false
	}
	validCount := func(c trafficCount) bool {
		return c.Packets <= 1<<53-1 && c.Bytes <= 1<<53-1 && c.Estimated <= 1<<53-1 && (c.Bytes+65535)/65536 <= c.Packets && c.Estimated >= c.Bytes+c.Packets*28 && c.Estimated <= c.Bytes+c.Packets*48
	}
	if !validCount(r.RX) || !validCount(r.TX) || r.SendErrors > 1<<53-1 || r.Dropped > 1<<53-1 {
		return false
	}
	seen := map[string]bool{}
	var rx, tx trafficCount
	for _, v := range r.Types {
		if (v.Direction != "rx" && v.Direction != "tx") || v.Type > 256 || v.Packets > 1<<53-1 || v.Bytes > 1<<53-1 {
			return false
		}
		key := v.Direction + string(rune(v.Type))
		if seen[key] {
			return false
		}
		seen[key] = true
		if v.Direction == "rx" {
			rx.Packets += v.Packets
			rx.Bytes += v.Bytes
		} else {
			tx.Packets += v.Packets
			tx.Bytes += v.Bytes
		}
	}
	if rx.Packets != r.RX.Packets || rx.Bytes != r.RX.Bytes || tx.Packets != r.TX.Packets || tx.Bytes != r.TX.Bytes || uint64(len(r.Events))+r.Dropped != rx.Packets+tx.Packets+r.SendErrors {
		return false
	}
	for _, e := range r.Events {
		if e.At > r.Elapsed || e.Type > 256 || e.Bytes < 0 || e.Bytes > 65536 {
			return false
		}
		if !e.Valid && e.Ack != 0 {
			return false
		}
		if e.Direction == "rx" {
			if e.Outcome != "socket_received" {
				return false
			}
		} else if e.Direction == "tx" {
			if e.Outcome != "socket_sent" && e.Outcome != "socket_error" {
				return false
			}
		} else {
			return false
		}
	}
	return true
}

// TrafficStore is a fixed-ID, bounded host spool. It never opens a caller path.
// Only typed, allowlisted worker metadata is persisted; no UDP payload is stored.
type TrafficStore struct {
	mu             sync.Mutex
	directory      string
	lock           *os.File
	records        map[string]captureRecord
	active         *captureSession
	closed, failed bool
}

func OpenTrafficStore(directory string) (*TrafficStore, error) {
	if err := os.MkdirAll(directory, 0700); err != nil {
		return nil, err
	}
	info, err := os.Lstat(directory)
	if err != nil || !info.IsDir() || info.Mode()&os.ModeSymlink != 0 {
		return nil, errors.New("traffic directory must be a real directory")
	}
	if err = os.Chmod(directory, 0700); err != nil {
		return nil, err
	}
	lockPath := filepath.Join(directory, ".lock")
	if info, e := os.Lstat(lockPath); e == nil && !info.Mode().IsRegular() {
		return nil, errors.New("invalid traffic lock")
	}
	f, err := os.OpenFile(lockPath, os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return nil, err
	}
	ok := false
	defer func() {
		if !ok {
			f.Close()
		}
	}()
	if err = lockTCPChatFile(f); err != nil {
		return nil, err
	}
	if err = f.Chmod(0600); err != nil {
		return nil, err
	}
	s := &TrafficStore{directory: directory, lock: f, records: map[string]captureRecord{}}
	entries, err := os.ReadDir(directory)
	if err != nil {
		return nil, err
	}
	if len(entries) > trafficMaxCaptures+1 {
		return nil, errors.New("traffic spool full or interrupted temporary files; inspect manually")
	}
	for _, e := range entries {
		if e.Name() == ".lock" {
			continue
		}
		id := strings.TrimSuffix(e.Name(), ".json")
		if !hexToken(id, 32) || e.Name() != id+".json" || e.Type()&os.ModeSymlink != 0 || e.IsDir() {
			return nil, errors.New("unexpected traffic spool entry")
		}
		info, err := e.Info()
		if err != nil || !info.Mode().IsRegular() || info.Size() > trafficMaxReportBytes {
			return nil, errors.New("traffic record too large")
		}
		file, err := os.Open(filepath.Join(directory, e.Name()))
		if err != nil {
			return nil, err
		}
		data, err := io.ReadAll(io.LimitReader(file, trafficMaxReportBytes+1))
		if err == nil {
			err = file.Chmod(0600)
		}
		file.Close()
		if err != nil || len(data) > trafficMaxReportBytes {
			return nil, errors.New("cannot read bounded traffic record")
		}
		var rec captureRecord
		if networkJSON(data, &rec) != nil || !rec.Request.valid() || rec.Request.ID != id || rec.Report != nil && !validTrafficReport(rec.Report, rec.Request, "") {
			return nil, errors.New("invalid saved traffic record")
		}
		switch rec.Error {
		case "", "worker_capture_unavailable", "collection_deadline", "worker_connection_lost", "worker_stop_unconfirmed", "collector_restarted":
		default:
			return nil, errors.New("invalid capture error")
		}
		switch rec.Status {
		case "starting", "running":
			rec.Status = "interrupted"
			rec.Error = "collector_restarted"
		case "saved":
			if rec.Report == nil || rec.Report.Status != "completed" || rec.Error != "" {
				return nil, errors.New("incomplete saved capture")
			}
		case "interrupted":
		default:
			return nil, errors.New("invalid capture state")
		}
		s.records[id] = rec
	}
	if err = syncTCPChatDirectory(directory); err != nil {
		return nil, err
	}
	ok = true
	return s, nil
}
func (s *TrafficStore) saveLocked(rec captureRecord) error {
	data, err := json.Marshal(rec)
	if err != nil || len(data) > trafficMaxReportBytes {
		return errors.New("traffic report limit exceeded")
	}
	path := filepath.Join(s.directory, rec.Request.ID+".json")
	if info, e := os.Lstat(path); e == nil && !info.Mode().IsRegular() {
		return errors.New("invalid traffic destination")
	}
	name, err := secret(8)
	if err != nil {
		return err
	}
	tmp := path + ".tmp-" + name
	f, err := os.OpenFile(tmp, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err != nil {
		return err
	}
	defer os.Remove(tmp)
	n, err := f.Write(data)
	if err == nil && n != len(data) {
		err = errors.New("short capture write")
	}
	if err == nil {
		err = f.Sync()
	}
	closeErr := f.Close()
	if err == nil {
		err = closeErr
	}
	if err != nil {
		return err
	}
	if err = os.Rename(tmp, path); err != nil {
		return err
	}
	if err = syncTCPChatDirectory(s.directory); err != nil {
		return err
	}
	s.records[rec.Request.ID] = rec
	return nil
}
func (s *TrafficStore) snapshot(id string) (captureRecord, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	r, ok := s.records[id]
	return r, ok
}
func (s *TrafficStore) list() []map[string]any {
	s.mu.Lock()
	defer s.mu.Unlock()
	ids := make([]string, 0, len(s.records))
	for id := range s.records {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	out := []map[string]any{}
	for _, id := range ids {
		r := s.records[id]
		row := map[string]any{"capture_id": id, "vm_id": r.Request.VM, "match_id": r.Request.Match, "collection_status": r.Status, "collection_error": r.Error, "duration_seconds": r.Request.Duration, "max_events": r.Request.MaxEvents, "downloadable": r.Report != nil && (r.Status == "saved" || r.Status == "interrupted")}
		if r.Report != nil {
			row["rx"] = r.Report.RX
			row["tx"] = r.Report.TX
			row["dropped_events"] = r.Report.Dropped
			row["send_errors"] = r.Report.SendErrors
			row["elapsed_ms"] = r.Report.Elapsed
		}
		out = append(out, row)
	}
	return out
}
