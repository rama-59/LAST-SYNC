// 計測値の収集と集計を検証するテスト。

package server

import (
	"bytes"
	"encoding/json"
	"errors"
	"net"
	"runtime"
	"testing"
	"time"

	"hkframework/battle/internal/precisetime"
	"hkframework/battle/protocol"
)

func TestMetricSamplesBoundAndPercentiles(t *testing.T) {
	var samples metricSamples
	for index := 1; index <= 100; index++ {
		samples.observe(float64(index))
	}
	result := samples.distribution()
	if result.P50 != 50 || result.P95 != 95 || result.P99 != 99 || result.Mean != 50.5 {
		t.Fatalf("unexpected nearest-rank distribution: %+v", result)
	}
	for index := 0; index < metricSampleCapacity; index++ {
		samples.observe(1)
	}
	if len(samples.values) != metricSampleCapacity || cap(samples.values) != metricSampleCapacity {
		t.Fatal("measurement storage grew beyond its fixed bound")
	}
	if samples.distribution().P99 != 1 || samples.count != metricSampleCapacity+100 {
		t.Fatal("ring did not replace old samples while preserving total count")
	}
}

// 準備期間の遅いTickを定常時の最大値へ混ぜず、段階別時間と直近イベントを保持することを確認する。
func TestTickAttributionWarmupAndEventRing(t *testing.T) {
	battle := &Server{}
	if err := battle.EnableMetrics(&bytes.Buffer{}, 5*time.Second); err != nil {
		t.Fatal(err)
	}
	m := battle.metrics
	start := metricNow().Add(-10 * time.Second)
	m.start(start)
	for index := 0; index < metricEventCapacity+3; index++ {
		battle.metricEvent("join_created", uint32(index+2))
	}
	events := m.detail.recentEvents()
	if len(events) != metricRecentEvents || events[len(events)-1].ClientID != metricEventCapacity+4 {
		t.Fatal("event ring did not retain newest events in order")
	}
	warm := start.Add(time.Second)
	m.detail.beginTick(warm, 60, 20)
	m.detail.mark("update", warm.Add(time.Millisecond))
	m.detail.endTick(warm.Add(1200*time.Millisecond), m)
	steady := start.Add(8 * time.Second)
	m.detail.beginTick(steady, 480, 20)
	m.detail.mark("input_and_movement", steady.Add(time.Millisecond))
	m.detail.current.InputMS = 1
	m.detail.mark("update", steady.Add(4*time.Millisecond))
	m.detail.mark("snapshot_build", steady.Add(8*time.Millisecond))
	m.detail.endTick(steady.Add(10*time.Millisecond), m)
	if m.detail.allMax.Tick != 60 || m.detail.steadyMax.Tick != 480 || m.fixed.maximum != 10 {
		t.Fatal("warmup contaminated steady maximum or tick attribution")
	}
	if m.detail.steadyMax.MovementMS != 2 || m.detail.steadyMax.UpdateMS != 4 || m.detail.steadyMax.BuildMS != 2 {
		t.Fatalf("wrong stage attribution: %+v", m.detail.steadyMax)
	}
}

func TestTrafficTypeAndReliableByteConservation(t *testing.T) {
	battle := &Server{}
	if err := battle.EnableMetrics(&bytes.Buffer{}, 0); err != nil {
		t.Fatal(err)
	}
	m := battle.metrics
	now := metricNow()
	m.start(now)
	payload, err := protocol.EncodeReliable([]protocol.ReliableEntry{{Sequence: 1, Type: protocol.PlayerKilled, Payload: []byte{1, 2, 3}}})
	if err != nil {
		t.Fatal(err)
	}
	size := len(payload) + protocol.HeaderSize
	m.sent(2, protocol.Reliable, size, nil, now)
	m.sentDetails(2, protocol.Reliable, payload, &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)}, now)
	reliable := m.byType[protocol.Reliable]
	if reliable.Bytes != m.traffic.Bytes || reliable.ProtocolHeaderBytes != 5 || reliable.NetworkHeaderBytes != 28 {
		t.Fatal("type/outer/network byte accounting mismatch")
	}
	if m.reliableInnerBytes[protocol.PlayerKilled]+m.reliableEnvelopeBytes+reliable.ProtocolHeaderBytes != reliable.Bytes {
		t.Fatal("reliable inner and envelope bytes do not sum to datagram")
	}
}

type delayedDiagnosticWriter struct{}

func (delayedDiagnosticWriter) Write(payload []byte) (int, error) {
	// 診断出力の待ちが入力確定の内数として見えることを、ゲーム処理を変えずに検証する。
	time.Sleep(25 * time.Millisecond)
	return len(payload), nil
}

func TestRewindDiagnosticWriteAttribution(t *testing.T) {
	battle := combatWorld(t)
	if err := battle.EnableMetrics(&bytes.Buffer{}, 0); err != nil {
		t.Fatal(err)
	}
	battle.SetDiagnosticOutput(delayedDiagnosticWriter{})
	battle.metrics.start(metricNow())
	detail := battle.metrics.detail
	detail.beginTick(metricNow(), battle.tick, len(battle.sessions))
	detail.mark("input_and_movement", metricNow())
	battle.validateViewDelay(battle.sessions[2], protocol.Command{Tick: battle.tick, ViewDelayTicks: 0})
	detail.endTick(metricNow(), battle.metrics)
	if detail.current.DiagnosticWrites != 1 || detail.current.DiagnosticWriteMS < 20 {
		t.Fatal("diagnostic writer delay was not attributed")
	}
	events := detail.recentEvents()
	if len(events) == 0 || events[len(events)-1].Kind != "rewind_warning" {
		t.Fatal("warning event absent from timing context")
	}
}

func TestPerformanceWarmupTrafficAndPeak(t *testing.T) {
	var output bytes.Buffer
	battle := &Server{}
	if err := battle.EnableMetrics(&output, time.Second); err != nil {
		t.Fatal(err)
	}
	metrics := battle.metrics
	started := metricNow().Add(-3 * time.Second)
	metrics.start(started)
	metrics.sent(2, protocol.WorldSnapshot, 1160, nil, started)
	if metrics.traffic.Packets != 0 {
		t.Fatal("warmup traffic included")
	}
	metrics.sent(2, protocol.WorldSnapshot, 1160, nil, started.Add(time.Second))
	metrics.sent(2, protocol.WorldSnapshot, 0, errors.New("write failed"), started.Add(time.Second))
	metrics.sampleRates(started.Add(time.Second + time.Millisecond))
	if metrics.traffic.PeakKbps != 0 {
		t.Fatal("partial window inflated the peak")
	}
	metrics.sampleRates(started.Add(2 * time.Second))
	if metrics.traffic.PeakKbps != 9.28 || metrics.sendErrors != 1 || metrics.maxDatagram != 1160 {
		t.Fatalf("incorrect traffic accounting: %+v", metrics.traffic)
	}
	metrics.snapshotSent(started.Add(time.Second), 1155, 0, 0)
	if metrics.snapshotRecipientPackets.distribution().P50 != 1 {
		t.Fatal("per-recipient snapshot packets not counted")
	}
	if err := metrics.finish(started.Add(3*time.Second), 1); err != nil {
		t.Fatal(err)
	}
	var report struct {
		Seconds float64                  `json:"measured_seconds"`
		Traffic metricTraffic            `json:"traffic"`
		Clients map[uint32]metricTraffic `json:"clients"`
		Timer   precisetime.Metadata     `json:"timer"`
	}
	if err := json.Unmarshal(output.Bytes(), &report); err != nil {
		t.Fatal(err)
	}
	if report.Seconds != 2 || report.Traffic.MeanKbps != 4.64 || report.Clients[2].Bytes != 1160 {
		t.Fatalf("incorrect final report: %+v", report)
	}
	if report.Timer != precisetime.Info() {
		t.Fatalf("timer metadata missing from report: %+v", report.Timer)
	}
}

func TestMetricDurationKeepsNanosecondsAndZero(t *testing.T) {
	var samples metricSamples
	samples.observe(milliseconds(100 * time.Nanosecond))
	samples.observe(0)
	if samples.values[0] != 0.0001 {
		t.Fatalf("sub-millisecond precision was lost: %g", samples.values[0])
	}
	if samples.values[1] != 0 {
		t.Fatal("genuine zero measurement was artificially increased")
	}
}

func TestPerformanceFinalGCTail(t *testing.T) {
	var output bytes.Buffer
	battle := &Server{}
	if err := battle.EnableMetrics(&output, 0); err != nil {
		t.Fatal(err)
	}
	metrics := battle.metrics
	metrics.start(metricNow())
	// 一秒未満で終了しても、この区間の GC を取りこぼさないことを確認する。
	runtime.GC()
	if err := metrics.finish(metricNow(), 0); err != nil {
		t.Fatal(err)
	}
	if metrics.gcPause.count == 0 {
		t.Fatal("final partial interval lost its GC cycle")
	}
}

func TestPerformanceDisabledAndInvalidSetup(t *testing.T) {
	battle := &Server{}
	if battle.metrics != nil {
		t.Fatal("metrics enabled by default")
	}
	if battle.EnableMetrics(nil, 0) == nil {
		t.Fatal("missing output accepted")
	}
	if battle.EnableMetrics(&bytes.Buffer{}, -time.Second) == nil {
		t.Fatal("negative warmup accepted")
	}
}
