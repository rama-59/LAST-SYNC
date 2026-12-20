package lobby

import (
	"context"
	"encoding/json"
	"errors"
	"sync"
	"time"
)

type captureSession struct {
	request captureRequest
	worker  Worker
	stop    chan struct{}
	done    chan struct{}
	once    sync.Once
}

func (c *captureSession) requestStop() { c.once.Do(func() { close(c.stop) }) }
func (l *Lobby) SetTrafficStore(s *TrafficStore) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.closed || len(l.matches) != 0 {
		return errors.New("attach capture store before reservations")
	}
	l.traffic = s
	return nil
}
func (s *TrafficStore) begin(req captureRequest, w Worker) (captureRecord, int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if old, ok := s.records[req.ID]; ok {
		if old.Request != req {
			return captureRecord{Error: "request_id_conflict"}, 409
		}
		return old, 200
	}
	if s.closed || s.failed {
		return captureRecord{Error: "capture_storage_unavailable"}, 503
	}
	if s.active != nil {
		return captureRecord{Error: "another_capture_is_running"}, 409
	}
	if len(s.records) >= trafficMaxCaptures {
		return captureRecord{Error: "capture_spool_full"}, 503
	}
	rec := captureRecord{Request: req, Status: "starting"}
	if err := s.saveLocked(rec); err != nil {
		s.failed = true
		return captureRecord{Error: "capture_write_uncertain"}, 503
	}
	c := &captureSession{request: req, worker: w, stop: make(chan struct{}), done: make(chan struct{})}
	s.active = c
	go s.collect(c)
	return rec, 202
}
func captureWorkerCall(ctx context.Context, c *captureSession, method, path string, body []byte) (int, []byte, error) {
	worker, ok := c.worker.(interface {
		AdminForMatch(context.Context, string, string, string, []byte) (int, []byte, error)
	})
	if !ok {
		return 0, nil, errors.New("match-scoped capture not supported")
	}
	callCtx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	return worker.AdminForMatch(callCtx, c.request.Match, method, path, body)
}
func (s *TrafficStore) collect(c *captureSession) {
	defer func() { s.mu.Lock(); s.active = nil; close(c.done); s.mu.Unlock() }()
	ctx, cancel := context.WithTimeout(context.Background(), time.Duration(c.request.Duration+10)*time.Second)
	defer cancel()
	rec := captureRecord{Request: c.request, Status: "interrupted", Error: "worker_capture_unavailable"}
	finish := func() {
		s.mu.Lock()
		defer s.mu.Unlock()
		if !s.failed {
			if s.saveLocked(rec) != nil {
				s.failed = true
			}
		}
	}
	code, data, err := captureWorkerCall(ctx, c, "GET", "/v1/state", nil)
	var state struct {
		Instance string `json:"instance_id"`
	}
	if err != nil || code != 200 || len(data) > trafficMaxReportBytes || json.Unmarshal(data, &state) != nil || !hexToken(state.Instance, 32) {
		finish()
		return
	}
	// Even an ambiguous start response or storage failure must attempt a scoped
	// stop. The worker's own duration limit is the final bound if transport fails.
	defer func() {
		if rec.Report != nil && rec.Report.Status == "completed" {
			return
		}
		stopCtx, stopCancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer stopCancel()
		stopBody, _ := json.Marshal(map[string]string{"capture_id": c.request.ID, "instance_id": state.Instance, "match_id": c.request.Match})
		_, _, _ = captureWorkerCall(stopCtx, c, "POST", "/v1/traffic/stop", stopBody)
	}()
	body, _ := json.Marshal(map[string]any{"capture_id": c.request.ID, "instance_id": state.Instance, "match_id": c.request.Match, "duration_seconds": c.request.Duration, "max_events": c.request.MaxEvents})
	code, data, err = captureWorkerCall(ctx, c, "POST", "/v1/traffic/start", body)
	decode := func(code int, data []byte, err error) *trafficReport {
		if err != nil || code != 200 || len(data) > trafficMaxReportBytes {
			return nil
		}
		var reply struct {
			Traffic   *trafficReport `json:"traffic"`
			Status    string         `json:"status,omitempty"`
			RequestID string         `json:"request_id,omitempty"`
			Error     string         `json:"error,omitempty"`
		}
		if networkJSON(data, &reply) != nil || !validTrafficReport(reply.Traffic, c.request, state.Instance) {
			return nil
		}
		return reply.Traffic
	}
	if report := decode(code, data, err); report != nil {
		rec.Report = report
		rec.Status = "running"
		rec.Error = ""
	} else {
		finish()
		return
	}
	checkpoint := func() bool {
		s.mu.Lock()
		defer s.mu.Unlock()
		if s.failed {
			return false
		}
		if s.saveLocked(rec) != nil {
			s.failed = true
			return false
		}
		return true
	}
	ticker := time.NewTicker(2 * time.Second)
	defer ticker.Stop()
	for {
		if rec.Report.Status == "completed" {
			rec.Status = "saved"
			finish()
			return
		}
		if !checkpoint() {
			return
		}
		stop := false
		select {
		case <-c.stop:
			stop = true
		case <-ctx.Done():
			rec.Status = "interrupted"
			rec.Error = "collection_deadline"
			finish()
			return
		case <-ticker.C:
		}
		path, method := "/v1/traffic/"+c.request.ID, "GET"
		var request []byte
		if stop {
			path, method = "/v1/traffic/stop", "POST"
			request, _ = json.Marshal(map[string]string{"capture_id": c.request.ID, "instance_id": state.Instance, "match_id": c.request.Match})
		}
		code, data, err = captureWorkerCall(ctx, c, method, path, request)
		report := decode(code, data, err)
		if report == nil {
			rec.Status = "interrupted"
			rec.Error = "worker_connection_lost"
			finish()
			return
		}
		rec.Report = report
		if stop && report.Status != "completed" {
			rec.Status = "interrupted"
			rec.Error = "worker_stop_unconfirmed"
			finish()
			return
		}
	}
}
func (s *TrafficStore) stopCapture(id string) (captureRecord, int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	rec, ok := s.records[id]
	if !ok {
		return captureRecord{Error: "capture_not_found"}, 404
	}
	if s.active != nil && s.active.request.ID == id {
		s.active.requestStop()
	}
	return rec, 200
}
func (s *TrafficStore) beforeRelease(ctx context.Context, matchID string) {
	s.mu.Lock()
	c := s.active
	if c != nil && c.request.Match == matchID {
		c.requestStop()
	} else {
		c = nil
	}
	s.mu.Unlock()
	if c != nil {
		select {
		case <-c.done:
		case <-ctx.Done():
		}
	}
}
func (s *TrafficStore) Close() {
	s.mu.Lock()
	s.closed = true
	c := s.active
	if c != nil {
		c.requestStop()
	}
	s.mu.Unlock()
	if c != nil {
		select {
		case <-c.done:
		case <-time.After(8 * time.Second):
		}
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.failed = true
	_ = s.lock.Close()
}
