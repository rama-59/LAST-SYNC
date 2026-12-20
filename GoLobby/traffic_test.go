package lobby

import (
	"context"
	"encoding/csv"
	"encoding/json"
	"errors"
	"fmt"
	"net/http/httptest"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"
)

type captureTestWorker struct {
	*fakeWorker
	muCapture     sync.Mutex
	report        *trafficReport
	starts, stops int
	fail, inject  bool
}

func (w *captureTestWorker) VMID() string { return "vm-1" }
func (w *captureTestWorker) AdminForMatch(_ context.Context, match, method, path string, body []byte) (int, []byte, error) {
	w.muCapture.Lock()
	defer w.muCapture.Unlock()
	if match != "match-1" {
		return 409, nil, nil
	}
	if w.fail {
		return 0, nil, errors.New("transport lost")
	}
	instance := strings.Repeat("a", 32)
	if path == "/v1/state" {
		return 200, []byte(`{"instance_id":"` + instance + `"}`), nil
	}
	if path == "/v1/traffic/start" {
		var req captureRequest
		json.Unmarshal(body, &req)
		w.starts++
		w.report = &trafficReport{ID: req.ID, Instance: instance, Match: match, Status: "running", Reason: "running", Started: time.Now().UTC(), Elapsed: 1, Duration: req.Duration, MaxEvents: req.MaxEvents,
			RX: trafficCount{2, 20, 76}, TX: trafficCount{1, 10, 38}, Types: []trafficType{{"rx", 1, 2, 20}, {"tx", 2, 1, 10}}, Events: []trafficEvent{{0, "rx", 1, 10, true, 1, "socket_received"}, {0, "tx", 2, 10, true, 1, "socket_sent"}, {1, "rx", 1, 10, true, 1, "socket_received"}}}
	}
	if path == "/v1/traffic/stop" {
		w.stops++
		if w.report == nil {
			return 404, nil, nil
		}
		ended := w.report.Started.Add(time.Millisecond)
		w.report.Ended = &ended
		w.report.Status = "completed"
		w.report.Reason = "stopped"
	}
	data, _ := json.Marshal(map[string]any{"traffic": w.report, "status": w.report.Status})
	if w.inject {
		data = []byte(strings.Replace(string(data), `"status":`, `"secret_payload":"must-not-save","status":`, 1))
	}
	return 200, data, nil
}
func trafficFixture(t *testing.T) (*TrafficStore, *captureTestWorker, captureRequest) {
	t.Helper()
	s, err := OpenTrafficStore(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(s.Close)
	w := &captureTestWorker{fakeWorker: &fakeWorker{}}
	return s, w, captureRequest{strings.Repeat("1", 32), "vm-1", "match-1", 10, 16}
}
func waitCapture(t *testing.T, s *TrafficStore, id, status string) captureRecord {
	t.Helper()
	deadline := time.Now().Add(6 * time.Second)
	for time.Now().Before(deadline) {
		if rec, ok := s.snapshot(id); ok && rec.Status == status {
			return rec
		}
		time.Sleep(5 * time.Millisecond)
	}
	rec, _ := s.snapshot(id)
	t.Fatalf("capture never became %s: %+v", status, rec)
	return rec
}
func waitCaptureDone(t *testing.T, s *TrafficStore) {
	t.Helper()
	s.mu.Lock()
	c := s.active
	s.mu.Unlock()
	if c == nil {
		return
	}
	select {
	case <-c.done:
	case <-time.After(6 * time.Second):
		t.Fatal("collector not stopped")
	}
}
func TestTrafficCaptureStopPersistenceReplayAndPartialRestart(t *testing.T) {
	s, w, req := trafficFixture(t)
	if _, code := s.begin(req, w); code != 202 {
		t.Fatal(code)
	}
	waitCapture(t, s, req.ID, "running")
	if _, code := s.begin(req, w); code != 200 {
		t.Fatal("replay", code)
	}
	other := req
	other.ID = strings.Repeat("2", 32)
	if _, code := s.begin(other, w); code != 409 {
		t.Fatal("concurrent capture")
	}
	conflict := req
	conflict.Duration++
	if _, code := s.begin(conflict, w); code != 409 {
		t.Fatal("conflicting ID")
	}
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	s.beforeRelease(ctx, req.Match)
	rec := waitCapture(t, s, req.ID, "saved")
	waitCaptureDone(t, s)
	if !validTrafficReport(rec.Report, req, "") || rec.Report.RX.Bytes != 20 || !strings.Contains(string(captureCSV(rec)), "socket_received") {
		t.Fatal("invalid retained report")
	}
	w.muCapture.Lock()
	starts, stops := w.starts, w.stops
	w.muCapture.Unlock()
	if starts != 1 || stops != 1 {
		t.Fatal("duplicate worker operation", starts, stops)
	}
	s.Close()
	again, err := OpenTrafficStore(s.directory)
	if err != nil {
		t.Fatal(err)
	}
	defer again.Close()
	if _, code := again.begin(req, w); code != 200 {
		t.Fatal("restart replay")
	}
	if info, _ := os.Stat(filepath.Join(s.directory, req.ID+".json")); runtime.GOOS != "windows" && info.Mode().Perm() != 0600 {
		t.Fatal("record permissions")
	}
	// A crashed collector's checkpoint is partial, never reported as completed.
	rec.Status = "running"
	rec.Report.Status = "running"
	rec.Report.Reason = "running"
	rec.Report.Ended = nil
	again.mu.Lock()
	err = again.saveLocked(rec)
	again.mu.Unlock()
	if err != nil {
		t.Fatal(err)
	}
	again.Close()
	restored, err := OpenTrafficStore(s.directory)
	if err != nil {
		t.Fatal(err)
	}
	defer restored.Close()
	partial, _ := restored.snapshot(req.ID)
	if partial.Status != "interrupted" || partial.Error != "collector_restarted" || partial.Report.RX.Bytes != 20 || restored.active != nil {
		t.Fatal("restart invented completion")
	}
}
func TestTrafficWorkerFailurePrivacyAndStorageBounds(t *testing.T) {
	for _, inject := range []bool{false, true} {
		t.Run(fmt.Sprint(inject), func(t *testing.T) {
			s, w, req := trafficFixture(t)
			w.inject = inject
			s.begin(req, w)
			if !inject {
				waitCapture(t, s, req.ID, "running")
				w.muCapture.Lock()
				w.fail = true
				w.muCapture.Unlock()
				s.stopCapture(req.ID)
			}
			rec := waitCapture(t, s, req.ID, "interrupted")
			waitCaptureDone(t, s)
			if !inject && rec.Report == nil {
				t.Fatal("partial checkpoint lost")
			}
			if inject && rec.Report != nil {
				t.Fatal("unknown worker field persisted")
			}
			data, _ := os.ReadFile(filepath.Join(s.directory, req.ID+".json"))
			if strings.Contains(string(data), "must-not-save") {
				t.Fatal("payload persisted")
			}
		})
	}
	t.Run("full", func(t *testing.T) {
		s, w, req := trafficFixture(t)
		s.mu.Lock()
		for i := 0; i < trafficMaxCaptures; i++ {
			r := req
			r.ID = fmt.Sprintf("%032x", i)
			s.records[r.ID] = captureRecord{Request: r, Status: "interrupted"}
		}
		s.mu.Unlock()
		req.ID = strings.Repeat("f", 32)
		if _, code := s.begin(req, w); code != 503 {
			t.Fatal("unbounded spool")
		}
	})
	t.Run("write failure", func(t *testing.T) {
		if runtime.GOOS == "windows" {
			t.Skip("open lock file prevents removing the directory on Windows")
		}
		s, w, req := trafficFixture(t)
		os.Remove(filepath.Join(s.directory, ".lock"))
		os.Remove(s.directory)
		if _, code := s.begin(req, w); code != 503 || !s.failed {
			t.Fatal("storage failure admitted capture")
		}
		w.muCapture.Lock()
		defer w.muCapture.Unlock()
		if w.starts != 0 {
			t.Fatal("worker started before durable reservation")
		}
	})
}
func TestTrafficSpoolRejectsSymlinksUnknownOversizeAndSecondWriter(t *testing.T) {
	s, _, _ := trafficFixture(t)
	if other, err := OpenTrafficStore(s.directory); err == nil {
		other.Close()
		t.Fatal("second writer")
	}
	for _, kind := range []string{"unknown", "oversize", "symlink", "secret", "corrupt"} {
		t.Run(kind, func(t *testing.T) {
			dir := t.TempDir()
			path := filepath.Join(dir, strings.Repeat("a", 32)+".json")
			switch kind {
			case "unknown":
				path = filepath.Join(dir, "arbitrary.log")
				os.WriteFile(path, []byte(`{}`), 0600)
			case "oversize":
				os.WriteFile(path, make([]byte, trafficMaxReportBytes+1), 0600)
			case "symlink":
				if err := os.Symlink("/etc/passwd", path); err != nil {
					t.Skip(err)
				}
			case "secret":
				os.WriteFile(path, []byte(`{"secret":"unsafe"}`), 0600)
			case "corrupt":
				os.WriteFile(path, []byte(`{"request":`), 0600)
			}
			if opened, err := OpenTrafficStore(dir); err == nil {
				opened.Close()
				t.Fatal("unsafe spool accepted")
			}
		})
	}
}
func TestTrafficHostAPIValidationAndDownloadsWithoutWorker(t *testing.T) {
	s, w, req := trafficFixture(t)
	l := &Lobby{traffic: s, matches: map[string]*match{req.Match: {worker: w}}}
	a := &AdminEndpoint{lobby: l}
	call := func(method, path, body string) *httptest.ResponseRecorder {
		r := httptest.NewRequest(method, path, strings.NewReader(body))
		r.Header.Set("Content-Type", "application/json")
		out := httptest.NewRecorder()
		if !a.handleCaptures(out, r) {
			t.Fatal("route")
		}
		return out
	}
	body, _ := json.Marshal(req)
	for _, bad := range []string{strings.Replace(string(body), `"duration_seconds":10`, `"duration_seconds":301`, 1), strings.Replace(string(body), `"max_events":16`, `"max_events":0`, 1), strings.Replace(string(body), `"max_events":16`, `"max_events":16,"max_events":32`, 1), strings.Replace(string(body), `"max_events":16`, `"max_events":null`, 1), strings.Replace(string(body), `"vm_id":"vm-1"`, `"vm_id":"../../etc"`, 1), strings.Replace(string(body), `"max_events":16`, `"max_events":16,"command":"sh"`, 1), "null"} {
		if got := call("POST", "/v1/captures/start", bad).Code; got != 400 {
			t.Fatal("bad request", got, bad)
		}
	}
	if got := call("POST", "/v1/captures/start", string(body)).Code; got != 202 {
		t.Fatal(got)
	}
	waitCapture(t, s, req.ID, "running")
	if got := call("GET", "/v1/captures/"+req.ID+"/download/json", "").Code; got != 409 {
		t.Fatal("download while running", got)
	}
	call("POST", "/v1/captures/stop", `{"capture_id":"`+req.ID+`"}`)
	waitCapture(t, s, req.ID, "saved")
	waitCaptureDone(t, s)
	l.matches = nil // Downloads remain host-local after the match/worker disappears.
	for _, format := range []string{"json", "csv"} {
		out := call("GET", "/v1/captures/"+req.ID+"/download/"+format, "")
		if out.Code != 200 || out.Body.Len() > trafficMaxReportBytes || !strings.Contains(out.Header().Get("Content-Disposition"), req.ID) {
			t.Fatal("download", out.Code)
		}
		if format == "csv" {
			if rows, err := csv.NewReader(strings.NewReader(out.Body.String())).ReadAll(); err != nil || len(rows) < 4 {
				t.Fatal("invalid CSV", err)
			}
		}
	}
	if call("GET", "/v1/captures", "").Code != 200 || call("GET", "/v1/captures/../../etc/passwd", "").Code != 400 || call("GET", "/v1/captures/"+req.ID+"/download/log", "").Code != 404 {
		t.Fatal("routing")
	}
}

func BenchmarkTrafficCheckpoint512(b *testing.B) {
	s, err := OpenTrafficStore(b.TempDir())
	if err != nil {
		b.Fatal(err)
	}
	defer s.Close()
	req := captureRequest{strings.Repeat("a", 32), "vm-1", "match-1", 300, 512}
	report := &trafficReport{ID: req.ID, Instance: strings.Repeat("b", 32), Match: req.Match, Status: "running", Reason: "running", Started: time.Now().UTC(), Duration: req.Duration, MaxEvents: 512, Elapsed: 1, RX: trafficCount{512, 512, 512 * 29}, Types: []trafficType{{"rx", 256, 512, 512}}}
	for i := 0; i < 512; i++ {
		report.Events = append(report.Events, trafficEvent{0, "rx", 256, 1, false, 0, "socket_received"})
	}
	rec := captureRecord{Request: req, Status: "running", Report: report}
	data, _ := json.Marshal(rec)
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		s.mu.Lock()
		err = s.saveLocked(rec)
		s.mu.Unlock()
		if err != nil {
			b.Fatal(err)
		}
	}
}
