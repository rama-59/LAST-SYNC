// 計測値の収集と集計を担当するファイル。

package server

import (
	"encoding/json"
	"fmt"
	"io"
	"math"
	"runtime"
	"sort"
	"time"

	"hkframework/battle/internal/precisetime"
	"hkframework/battle/protocol"
)

// metricSampleCapacity は分位点計算のために保持する標本数の上限。
const metricSampleCapacity = 65536

// metricClientCapacity は個別に計測するクライアント数の上限。
const metricClientCapacity = 128

// metricHeapCapacity は保持するヒープ使用量の標本数の上限（1秒ごと、約1時間分）。
const metricHeapCapacity = 3600

// 標本数を固定し、長時間の負荷試験で計測器自身がメモリを増やし続けない。
// 分位点は直近 capacity 件、件数・平均・最大は計測期間全体を表す。
type metricSamples struct {
	values         []float64 // 直近 capacity 件の標本（リングバッファ）。
	count          uint64    // 計測期間全体の標本数。
	total, maximum float64   // 計測期間全体の合計と最大値。
}

// observe は標本を1つ加える（保持数を超えたら古いものから上書き）。
func (samples *metricSamples) observe(value float64) {
	if samples.values == nil {
		samples.values = make([]float64, 0, metricSampleCapacity)
	}
	if len(samples.values) < metricSampleCapacity {
		samples.values = append(samples.values, value)
	} else {
		samples.values[samples.count%metricSampleCapacity] = value
	}
	samples.count++
	samples.total += value
	if value > samples.maximum {
		samples.maximum = value
	}
}

// observeSince は enabled のときだけ started からの経過時間（ms）を標本に加える。
func (samples *metricSamples) observeSince(started time.Time, enabled bool) {
	if enabled {
		samples.observe(float64(metricSince(started)) / float64(time.Millisecond))
	}
}

// metricDistribution は標本の分布の要約（JSON 出力用）。
type metricDistribution struct {
	Count    uint64  `json:"count"`    // 全標本数。
	Retained int     `json:"retained"` // 分位点の計算に使った保持標本数。
	Mean     float64 `json:"mean"`     // 平均。
	P50      float64 `json:"p50"`      // 中央値。
	P95      float64 `json:"p95"`      // 95パーセンタイル。
	P99      float64 `json:"p99"`      // 99パーセンタイル。
	Max      float64 `json:"max"`      // 最大値。
}

// distribution は保存中の標本をコピーして並べ替え、収集中のリング順序を変更せず分位点を求める。
func (samples *metricSamples) distribution() metricDistribution {
	result := metricDistribution{Count: samples.count, Retained: len(samples.values), Max: samples.maximum}
	if samples.count == 0 {
		return result
	}
	result.Mean = samples.total / float64(samples.count)
	ordered := append([]float64(nil), samples.values...)
	sort.Float64s(ordered)
	percentile := func(fraction float64) float64 {
		return ordered[int(math.Ceil(float64(len(ordered))*fraction))-1]
	}
	result.P50, result.P95, result.P99 = percentile(.50), percentile(.95), percentile(.99)
	return result
}

// metricTraffic は送信量の集計（全体・クライアント別・パケット種別別）。
type metricTraffic struct {
	ProtocolHeaderBytes uint64  `json:"protocol_header_bytes"`         // プロトコル共通ヘッダーの合計 byte。
	NetworkHeaderBytes  uint64  `json:"estimated_ip_udp_header_bytes"` // IP/UDP ヘッダーの推定合計 byte。
	Bytes               uint64  `json:"udp_bytes"`                     // UDP 本文の合計 byte。
	Packets             uint64  `json:"packets"`                       // 送信パケット数。
	MeanKbps            float64 `json:"mean_kbps"`                     // 計測期間全体の平均送信レート（kbps）。
	PeakKbps            float64 `json:"peak_window_kbps"`              // 1秒以上の窓で見た最大送信レート（kbps）。
	windowBytes         uint64  // 前回のレート計算時点の Bytes。
}

// rate は前回からの送信量で窓のレートを計算し、最大レートを更新する。
func (traffic *metricTraffic) rate(seconds float64) {
	// 一秒未満の端数窓は、数パケットの位相差でピークを過大にしないため除外する。
	if seconds >= 1 {
		kbps := float64(traffic.Bytes-traffic.windowBytes) * 8 / seconds / 1000
		if kbps > traffic.PeakKbps {
			traffic.PeakKbps = kbps
		}
	}
	traffic.windowBytes = traffic.Bytes
}

// metricHeap はある時点のヒープ使用量の標本。
type metricHeap struct {
	Seconds   float64 `json:"seconds"`          // 計測開始からの経過秒。
	HeapAlloc uint64  `json:"heap_alloc_bytes"` // 割り当て済みヒープ（byte）。
	HeapInuse uint64  `json:"heap_inuse_bytes"` // 使用中のヒープスパン（byte）。
	Sessions  int     `json:"sessions"`         // その時点のセッション数。
}

// performanceMetrics は負荷試験用の性能計測値を集める。Run の goroutine だけが更新する。
type performanceMetrics struct {
	delta                                                       deltaMetrics                           // 差分スナップショットの計測値。
	queueOverflow                                               uint64                                 // 戦闘イベントキューの溢れ回数。
	eventBundleFallbacks                                        uint64                                 // イベントをスナップショットに同梱できず単独送信へ戻した回数。
	visibleOthers, interestMS                                   metricSamples                          // 受信者ごとの可視他プレイヤー数、可視対象選択にかかった時間（ms）。
	reliablePendingPeak                                         int                                    // 信頼配送の ACK 待ち件数の最大値。
	baselineRequests, baselineDeferred                          uint64                                 // 完全スナップショット要求の受付数と、間隔制限で後回しにした数。
	interestUnique                                              map[uint32]int                         // クライアントごとに一度でも可視対象になったスロット数。
	deliveryWrites, deliveryTickWrites, deliveryRecipients      metricSamples                          // 固定更新Tickごとの送信回数、配信Tickごとの送信回数、配信Tickごとの受信者数。
	quantizedOmitted                                            uint64                                 // パケット容量のためスナップショットから省いたエンティティ数。
	quantPublicAbsolute, quantPublicDelta, quantShotBytes       metricSamples                          // 完全状態レコード・差分レコード・量子化弾道それぞれの byte 数。
	traceEvents, traceTargets, damageEvents, damageTargets      uint64                                 // 弾道イベント数とその送信先数、ダメージイベント数とその送信先数。
	logPreparationMS, firstLogMS                                float64                                // ログ時刻の準備時間、初期化後の最初のログ出力までの時間（ms）。
	shots                                                       uint64                                 // 受け付けた射撃数。
	shotsByClient                                               map[uint32]uint64                      // クライアントごとの受け付けた射撃数。
	queueDropped                                                uint64                                 // 上限超過で捨てた戦闘イベント数。
	queuePeak                                                   int                                    // 戦闘イベントキュー長の最大値。
	detail                                                      *detailedMetrics                       // Tick ごとの詳細診断。
	byType                                                      map[protocol.PacketType]*metricTraffic // パケット種別ごとの送信量。
	reliableInnerBytes                                          map[protocol.PacketType]uint64         // 信頼配送の中身の種別ごとの合計 byte。
	reliableEnvelopeBytes                                       uint64                                 // 信頼配送の外側包装の合計 byte。
	output                                                      io.Writer                              // 計測結果（JSON）の出力先。
	warmup                                                      time.Duration                          // 計測から除外する立ち上がり時間。
	readyAt, windowAt, runtimeAt                                time.Time                              // readyAt: 計測開始時刻、windowAt: 送信レート窓の開始、runtimeAt: 前回のランタイム（GC・ヒープ）標本の時刻。
	fixed, build, encode, send                                  metricSamples                          // 固定更新・スナップショット構築・符号化・送信の所要時間（ms）。
	snapshotPayload, snapshotFanoutBytes, snapshotFanoutPackets metricSamples                          // スナップショット本文の大きさ、配信Tickごとの全受信者への送信 byte・パケット数。
	snapshotRecipientBytes, snapshotRecipientPackets            metricSamples                          // 受信者1人あたりのスナップショット送信 byte・パケット数。
	snapshotRecipients                                          map[uint32]*metricTraffic              // 受信者ごとのスナップショット送信量。
	gcPause                                                     metricSamples                          // GC の停止時間（ms）。
	traffic                                                     metricTraffic                          // 全体の送信量。
	clients                                                     map[uint32]*metricTraffic              // クライアントごとの送信量。
	snapshotBytes, snapshotPackets                              uint64                                 // スナップショットの合計送信 byte・パケット数。
	sendErrors, maxDatagram                                     uint64                                 // 送信エラー数、最大データグラムサイズ（byte）。
	gcReadyWall                                                 uint64                                 // 計測開始時刻の壁時計表現（ns）。これ以降に終わった GC だけを数える。
	gcPrevious                                                  uint32                                 // 前回標本時点の GC 回数。
	gcUnobserved                                                uint64                                 // ランタイムの記録範囲を超えて停止時間を取れなかった GC 回数。
	heap                                                        []metricHeap                           // ヒープ使用量の標本。
	heapCount                                                   uint64                                 // これまでに取ったヒープ標本の総数。
}

// EnableMetrics は Run 前だけに呼ぶ。省略時は nil のままで時計採取・標本確保を行わない。
// 出力は終了時に一度だけ行い、測定中のディスク書込みを避ける。
func (server *Server) EnableMetrics(output io.Writer, warmup time.Duration) error {
	if output == nil {
		return fmt.Errorf("metrics output required")
	}
	if warmup < 0 {
		return fmt.Errorf("metrics warmup cannot be negative")
	}
	if server.connection != nil {
		return fmt.Errorf("enable metrics before Run")
	}
	server.metrics = &performanceMetrics{output: output, warmup: warmup, clients: make(map[uint32]*metricTraffic), snapshotRecipients: make(map[uint32]*metricTraffic),
		detail: &detailedMetrics{clients: make(map[uint32]*simulatedClient)}, byType: make(map[protocol.PacketType]*metricTraffic), reliableInnerBytes: make(map[protocol.PacketType]uint64), shotsByClient: make(map[uint32]uint64)}
	return nil
}

// start は計測を開始し、立ち上がり時間後を集計開始時刻にする。
func (metrics *performanceMetrics) start(now time.Time) {
	metrics.detail.started = now
	metrics.readyAt = now.Add(metrics.warmup)
	metrics.windowAt = metrics.readyAt
	metrics.runtimeAt = metrics.readyAt
	// MemStats.PauseEnd uses the runtime wall clock, not our QPC-anchored wall
	// estimate. Translate the readiness delay at the boundary instead of
	// comparing timestamps from different wall-clock origins.
	metrics.gcReadyWall = uint64(time.Now().Add(metrics.readyAt.Sub(metricNow())).UnixNano())
	var memory runtime.MemStats
	runtime.ReadMemStats(&memory)
	metrics.gcPrevious = memory.NumGC
}

// active は now が集計期間内（立ち上がり後）かを返す。
func (metrics *performanceMetrics) active(now time.Time) bool {
	return !now.Before(metrics.readyAt)
}

// sent は送信1回分の量を全体・クライアント別・種別別の集計に加える。
func (metrics *performanceMetrics) sent(id uint32, kind protocol.PacketType, size int, err error, now time.Time) {
	if !metrics.active(now) {
		return
	}
	if err != nil {
		metrics.sendErrors++
		return
	}
	metrics.traffic.Bytes += uint64(size)
	metrics.traffic.Packets++
	metrics.traffic.ProtocolHeaderBytes += protocol.HeaderSize
	trafficType := metrics.byType[kind]
	if trafficType == nil {
		trafficType = &metricTraffic{}
		metrics.byType[kind] = trafficType
	}
	trafficType.Bytes += uint64(size)
	trafficType.Packets++
	trafficType.ProtocolHeaderBytes += protocol.HeaderSize
	if uint64(size) > metrics.maxDatagram {
		metrics.maxDatagram = uint64(size)
	}
	client := metrics.clients[id]
	if client == nil {
		if len(metrics.clients) < metricClientCapacity {
			client = &metricTraffic{}
			metrics.clients[id] = client
		}
	}
	if client != nil {
		client.Bytes += uint64(size)
		client.Packets++
		client.ProtocolHeaderBytes += protocol.HeaderSize
	}
	if kind == protocol.WorldSnapshot || kind == protocol.QuantizedSnapshot || kind == protocol.SnapshotEvents {
		metrics.snapshotBytes += uint64(size)
		metrics.snapshotPackets++
		// この配信一回における接続ごとの実送信数。候補アドレスへの重複送信も含む。
		recipient := metrics.snapshotRecipients[id]
		if recipient == nil {
			if len(metrics.snapshotRecipients) < metricClientCapacity {
				recipient = &metricTraffic{}
				metrics.snapshotRecipients[id] = recipient
			}
		}
		if recipient != nil {
			recipient.Bytes += uint64(size)
			recipient.Packets++
		}
	}
}

// snapshotSent はスナップショット配信1回分の時間と送信量を集計に加える。
func (metrics *performanceMetrics) snapshotSent(started time.Time, payload int, beforeBytes, beforePackets uint64) {
	if !metrics.active(started) {
		return
	}
	metrics.send.observeSince(started, true)
	metrics.snapshotPayload.observe(float64(payload))
	metrics.snapshotFanoutBytes.observe(float64(metrics.snapshotBytes - beforeBytes))
	metrics.snapshotFanoutPackets.observe(float64(metrics.snapshotPackets - beforePackets))
	for _, recipient := range metrics.snapshotRecipients {
		metrics.snapshotRecipientBytes.observe(float64(recipient.Bytes))
		metrics.snapshotRecipientPackets.observe(float64(recipient.Packets))
	}
}

// sampleRuntime は約1秒ごとに GC 停止時間とヒープ使用量を採取する。force なら間隔に関係なく採取する。
func (metrics *performanceMetrics) sampleRuntime(now time.Time, sessions int, force bool) {
	if !metrics.active(now) {
		return
	}
	// 約一秒ごとに採取し、終了時だけ最後の短い区間も回収する。
	if !force {
		if now.Sub(metrics.runtimeAt) < time.Second {
			return
		}
	}
	var memory runtime.MemStats
	runtime.ReadMemStats(&memory)
	count := uint64(memory.NumGC - metrics.gcPrevious)
	if count > uint64(len(memory.PauseNs)) {
		metrics.gcUnobserved += count - uint64(len(memory.PauseNs))
		count = uint64(len(memory.PauseNs))
	}
	for offset := uint64(0); offset < count; offset++ {
		index := (uint64(memory.NumGC) - 1 - offset) % uint64(len(memory.PauseNs))
		// 開始時刻より前の GC を除外する。warmup 中も履歴が一周しなければ正しく切り分けられる。
		if memory.PauseEnd[index] >= metrics.gcReadyWall {
			metrics.gcPause.observe(float64(memory.PauseNs[index]) / float64(time.Millisecond))
		}
	}
	metrics.gcPrevious = memory.NumGC
	metrics.runtimeAt = now
	entry := metricHeap{now.Sub(metrics.readyAt).Seconds(), memory.HeapAlloc, memory.HeapInuse, sessions}
	if len(metrics.heap) < metricHeapCapacity {
		metrics.heap = append(metrics.heap, entry)
	} else {
		metrics.heap[metrics.heapCount%metricHeapCapacity] = entry
	}
	metrics.heapCount++
	metrics.sampleRates(now)
}

// sampleRates は1秒以上経っていれば送信レートの窓を締めて最大レートを更新する。
func (metrics *performanceMetrics) sampleRates(now time.Time) {
	seconds := now.Sub(metrics.windowAt).Seconds()
	if seconds < 1 {
		return
	}
	metrics.traffic.rate(seconds)
	for _, client := range metrics.clients {
		client.rate(seconds)
	}
	for _, trafficType := range metrics.byType {
		trafficType.rate(seconds)
	}
	metrics.windowAt = now
}

// finish は計測を締め、結果を JSON で出力する。
func (metrics *performanceMetrics) finish(now time.Time, sessions int) error {
	seconds := math.Max(0, now.Sub(metrics.readyAt).Seconds())
	// 平均は端数を含む全期間、ピークは一秒以上の完了した窓だけから算出する。
	metrics.sampleRuntime(now, sessions, true)
	metrics.sampleRates(now)
	if seconds > 0 {
		metrics.traffic.MeanKbps = float64(metrics.traffic.Bytes) * 8 / seconds / 1000
		for _, client := range metrics.clients {
			client.MeanKbps = float64(client.Bytes) * 8 / seconds / 1000
		}
		for _, trafficType := range metrics.byType {
			trafficType.MeanKbps = float64(trafficType.Bytes) * 8 / seconds / 1000
		}
	}
	sort.Slice(metrics.heap, func(i, j int) bool { return metrics.heap[i].Seconds < metrics.heap[j].Seconds })
	return json.NewEncoder(metrics.output).Encode(struct {
		Seconds            float64                                `json:"measured_seconds"`
		Warmup             float64                                `json:"warmup_seconds"`
		Fixed              metricDistribution                     `json:"fixed_update_ms"`
		Build              metricDistribution                     `json:"snapshot_build_ms"`
		Encode             metricDistribution                     `json:"snapshot_encode_ms"`
		Send               metricDistribution                     `json:"snapshot_send_ms"`
		Payload            metricDistribution                     `json:"snapshot_payload_bytes"`
		FanoutBytes        metricDistribution                     `json:"snapshot_fanout_udp_bytes"`
		FanoutPackets      metricDistribution                     `json:"snapshot_fanout_packets"`
		RecipientBytes     metricDistribution                     `json:"snapshot_recipient_udp_bytes"`
		RecipientPackets   metricDistribution                     `json:"snapshot_recipient_packets"`
		Traffic            metricTraffic                          `json:"traffic"`
		Clients            map[uint32]*metricTraffic              `json:"clients"`
		SendErrors         uint64                                 `json:"send_errors"`
		MaxDatagram        uint64                                 `json:"max_udp_datagram_bytes"`
		GC                 metricDistribution                     `json:"gc_pause_ms"`
		GCUnobserved       uint64                                 `json:"gc_unobserved_cycles"`
		Heap               []metricHeap                           `json:"heap_samples"`
		Detail             detailedReport                         `json:"diagnostics"`
		ByType             map[protocol.PacketType]*metricTraffic `json:"traffic_by_packet_type"`
		ReliableInner      map[protocol.PacketType]uint64         `json:"reliable_inner_payload_bytes"`
		ReliableEnvelope   uint64                                 `json:"reliable_envelope_bytes"`
		LogPreparation     float64                                `json:"log_time_preparation_ms"`
		FirstLog           float64                                `json:"first_log_after_init_ms"`
		Shots              uint64                                 `json:"accepted_shots"`
		ShotsByClient      map[uint32]uint64                      `json:"accepted_shots_by_client"`
		QueueDropped       uint64                                 `json:"combat_queue_dropped"`
		QueuePeak          int                                    `json:"combat_queue_peak"`
		Timer              precisetime.Metadata                   `json:"timer"`
		Omitted            uint64                                 `json:"quantized_snapshot_omitted_entities"`
		PublicAbsolute     metricDistribution                     `json:"public_absolute_record_bytes"`
		PublicDelta        metricDistribution                     `json:"public_delta_record_bytes"`
		QuantShot          metricDistribution                     `json:"quantized_shot_bytes"`
		TraceEvents        uint64                                 `json:"trace_events"`
		TraceTargets       uint64                                 `json:"trace_recipient_targets"`
		DamageEvents       uint64                                 `json:"damage_events"`
		DamageTargets      uint64                                 `json:"damage_recipient_targets"`
		WritesPerTick      metricDistribution                     `json:"udp_writes_per_fixed_tick"`
		WritesPerDelivery  metricDistribution                     `json:"udp_writes_per_snapshot_tick"`
		DeliveryRecipients metricDistribution                     `json:"recipients_per_snapshot_tick"`
		BatchBackend       string                                 `json:"batch_backend_build"`
		VisibleOthers      metricDistribution                     `json:"visible_other_players"`
		InterestMS         metricDistribution                     `json:"interest_selection_ms_per_recipient"`
		ReliablePeak       int                                    `json:"reliable_pending_peak"`
		BaselineRequests   uint64                                 `json:"baseline_requests"`
		BaselineDeferred   uint64                                 `json:"baseline_requests_deferred"`
		InterestUnique     map[uint32]int                         `json:"aoi_unique_selected_slots_per_client"`
		BundleFallbacks    uint64                                 `json:"event_bundle_fallbacks"`
		Delta              deltaMetrics                           `json:"snapshot_delta"`
		QueueOverflow      uint64                                 `json:"combat_queue_overflow"`
	}{seconds, metrics.warmup.Seconds(), metrics.fixed.distribution(), metrics.build.distribution(),
		metrics.encode.distribution(), metrics.send.distribution(), metrics.snapshotPayload.distribution(),
		metrics.snapshotFanoutBytes.distribution(), metrics.snapshotFanoutPackets.distribution(), metrics.snapshotRecipientBytes.distribution(), metrics.snapshotRecipientPackets.distribution(), metrics.traffic,
		metrics.clients, metrics.sendErrors, metrics.maxDatagram, metrics.gcPause.distribution(), metrics.gcUnobserved, metrics.heap,
		metrics.detail.report(), metrics.byType, metrics.reliableInnerBytes, metrics.reliableEnvelopeBytes,
		metrics.logPreparationMS, metrics.firstLogMS, metrics.shots, metrics.shotsByClient, metrics.queueDropped, metrics.queuePeak, precisetime.Info(),
		metrics.quantizedOmitted, metrics.quantPublicAbsolute.distribution(), metrics.quantPublicDelta.distribution(), metrics.quantShotBytes.distribution(),
		metrics.traceEvents, metrics.traceTargets, metrics.damageEvents, metrics.damageTargets,
		metrics.deliveryWrites.distribution(), metrics.deliveryTickWrites.distribution(), metrics.deliveryRecipients.distribution(), batchBackend,
		metrics.visibleOthers.distribution(), metrics.interestMS.distribution(), metrics.reliablePendingPeak, metrics.baselineRequests, metrics.baselineDeferred, metrics.interestUnique, metrics.eventBundleFallbacks, metrics.delta, metrics.queueOverflow})
}
