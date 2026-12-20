package lobby

import (
	"context"
	"encoding/json"
	"errors"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

type monitorTestPool struct {
	slots []FleetSlot
	ended []FleetSlot
}

func (p *monitorTestPool) FleetSlots() []FleetSlot   { return p.slots }
func (p *monitorTestPool) FleetHistory() []FleetSlot { return p.ended }
func (p *monitorTestPool) SetFleetLimit(vm string, limit int) error {
	if limit > 2 {
		return errors.New("insufficient configured slots")
	}
	for i := range p.slots {
		if p.slots[i].VM == vm {
			p.slots[i].Limit = limit
		}
	}
	return nil
}

type monitorTestWorker struct {
	Worker
	slot, match, state string
}

func (w monitorTestWorker) VMID() string { return w.slot }
func (w monitorTestWorker) AdminForMatch(_ context.Context, match, method, path string, _ []byte) (int, []byte, error) {
	if match != w.match || method != "GET" || path != "/v1/state" {
		return 409, nil, errors.New("wrong scope")
	}
	return 200, []byte(w.state), nil
}

func TestFleetMonitorScopedConcurrentLoadAndHistory(t *testing.T) {
	start := time.Now().Add(-time.Minute)
	p := &monitorTestPool{slots: []FleetSlot{
		{VM: "tdm", Role: "tdm", SlotID: "slot1", MatchID: "a", Busy: true, Started: start},
		{VM: "tdm", Role: "tdm", SlotID: "slot2", MatchID: "b", Busy: true, Started: start},
		{VM: "br", Role: "br", SlotID: "slot3", MatchID: "c", Busy: true, Started: start},
	}, ended: []FleetSlot{{VM: "br", SlotID: "slot3", MatchID: "old", Started: start.Add(-time.Minute), Ended: start}}}
	l := &Lobby{matches: map[string]*match{
		"a": {worker: monitorTestWorker{slot: "slot1", match: "a", state: `{"connected_clients":2,"process_load":{"cpu_pct":33.5,"rss_bytes":98304}}`}},
		"b": {worker: monitorTestWorker{slot: "slot2", match: "b", state: `{"connected_clients":8,"process_load":{"cpu_pct":105,"rss_bytes":65536}}`}},
		"c": {worker: monitorTestWorker{slot: "oldSlot", match: "c", state: `{"connected_clients":100}`}},
	}}
	m := &fleetMonitor{lobby: l, pool: p}
	m.collect(context.Background())
	sum := m.samples[0]
	if sum.Matches != 3 || sum.Responded != 2 || sum.CPUCount != 2 || sum.RSSCount != 2 || sum.CPU != 138.5 || sum.RSS != 163840 || sum.Players != 10 {
		t.Fatalf("partial aggregate %#v", sum)
	}
	l.matches["a"].worker = nil
	m.collect(context.Background())
	if m.samples[0] != sum || m.samples[1].CPU != 105 || m.readings["a"].Players != nil {
		t.Fatal("stale reading included or previous snapshot modified")
	}
	m.samples = make([]fleetLoadTotal, fleetHistorySize)
	m.collect(context.Background())
	if len(m.samples) != fleetHistorySize || m.samples[fleetHistorySize-1].CPU != 105 {
		t.Fatal("history not bounded")
	}
	a := AdminEndpoint{fleet: m}
	r := httptest.NewRequest("GET", "/v1/fleet", nil)
	w := httptest.NewRecorder()
	a.handleFleet(w, r)
	var result struct {
		Finished []fleetSlotView
		Slots    []fleetSlotView
		Samples  []fleetLoadTotal
	}
	if w.Code != 200 || json.Unmarshal(w.Body.Bytes(), &result) != nil || len(result.Finished) != 1 || result.Finished[0].End != start.UnixMilli() || len(result.Slots) != 3 || len(result.Samples) != fleetHistorySize {
		t.Fatal("timeline response", w.Code)
	}
	for _, tc := range []struct {
		vm             string
		matches, count int
	}{{"tdm", 2, 1}, {"br", 1, 0}} {
		w = httptest.NewRecorder()
		a.handleFleet(w, httptest.NewRequest("GET", "/v1/fleet/history/"+tc.vm, nil))
		if w.Code != 200 || json.Unmarshal(w.Body.Bytes(), &result) != nil {
			t.Fatal("guest history", w.Code)
		}
		last := result.Samples[len(result.Samples)-1]
		if last.Matches != tc.matches || last.CPUCount != tc.count || last.At != m.samples[len(m.samples)-1].At {
			t.Fatal("guest history", tc, last)
		}
	}
}

func TestFleetLimitRejectsStaleInvalidAndUnknown(t *testing.T) {
	p := &monitorTestPool{slots: []FleetSlot{{VM: "tdm", Limit: 2}}}
	a := AdminEndpoint{fleet: &fleetMonitor{pool: p, lobby: &Lobby{closed: true}}}
	for _, tc := range []struct {
		body string
		code int
	}{
		{`{"vm":"tdm","limit":0}`, 400},
		{`{"vm":"tdm","expected_limit":1,"limit":0}`, 409},
		{`{"vm":"missing","expected_limit":2,"limit":0}`, 404},
		{`{"vm":"tdm","expected_limit":2,"limit":3}`, 409},
		{`{"vm":"tdm","expected_limit":2,"limit":1}`, 200},
		{`{"vm":"tdm","expected_limit":2,"limit":0}`, 409},
	} {
		r := httptest.NewRequest("POST", "/v1/fleet/limit", strings.NewReader(tc.body))
		r.Header.Set("Content-Type", "application/json")
		w := httptest.NewRecorder()
		a.handleFleet(w, r)
		if w.Code != tc.code {
			t.Errorf("%s: got %d, want %d", tc.body, w.Code, tc.code)
		}
	}
}
