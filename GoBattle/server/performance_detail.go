// tick 内の処理時間とイベントの詳細計測を担当するファイル。

package server

import (
	"net"
	"runtime"
	"time"

	"hkframework/battle/protocol"
)

// metricEventCapacity は保持するセッションイベント数の上限。
const metricEventCapacity = 64

// metricSlowTickCapacity は記録する遅い Tick の上限数。
const metricSlowTickCapacity = 64

// metricRecentEvents は遅い Tick の診断に添える直近イベント数。
const metricRecentEvents = 16

// milliseconds は時間を ms の小数に変換する。
func milliseconds(duration time.Duration) float64 {
	return float64(duration) / float64(time.Millisecond)
}

// metricEvent は接続・切断などのセッションイベント1件。
type metricEvent struct {
	At       time.Time `json:"at"`        // 発生時刻。
	Tick     uint32    `json:"tick"`      // 発生時のTick。
	Kind     string    `json:"kind"`      // イベントの種類。
	ClientID uint32    `json:"client_id"` // 対象のクライアントID。
}

// 外側の各段階は排他的。UDP送信時間は保守・戦闘・Snapshot送信に含まれる内数。
// receive系はfixedUpdateの外で、前回tick後から今回tick前までの累積を関連付ける。
type tickDiagnostic struct {
	UDPWrites            int                 `json:"udp_write_calls"`                   // この Tick の UDP 送信回数。
	SnapshotRecipients   int                 `json:"snapshot_recipients"`               // スナップショットの受信者数。
	CombatMS             float64             `json:"combat_event_send_ms"`              // 戦闘イベント送信の所要時間（ms）。
	LastSessionEvent     *metricEvent        `json:"last_session_event,omitempty"`      // この Tick より前の直近のセッションイベント。
	DiagnosticWriteMS    float64             `json:"diagnostic_log_write_ms_inclusive"` // 診断ログ書き込みの所要時間（ms、他段階の内数）。
	DiagnosticWrites     int                 `json:"diagnostic_log_writes"`             // 診断ログの書き込み回数。
	Tick                 uint32              `json:"tick"`                              // Tick 番号。
	At                   time.Time           `json:"started_at"`                        // 固定更新の開始時刻。
	EndedAt              time.Time           `json:"ended_at"`                          // 固定更新の終了時刻。
	SinceStartMS         float64             `json:"since_start_ms"`                    // 計測開始からの経過時間（ms）。
	Warmup               bool                `json:"warmup"`                            // 立ち上がり期間中の Tick なら true。
	Sessions             int                 `json:"sessions"`                          // セッション数。
	FixedMS              float64             `json:"fixed_ms"`                          // 固定更新全体の所要時間（ms）。
	LatenessMS           float64             `json:"scheduled_lateness_ms"`             // 予定時刻からの開始遅れ（ms）。
	ReceiveMS            float64             `json:"preceding_receive_work_ms"`         // 前回 Tick 後から今回までの受信処理時間（ms）。
	ReceiveAggregationMS float64             `json:"preceding_receive_aggregation_ms"`  // 同期間の入力集約時間（ms）。
	ReceivePackets       int                 `json:"preceding_receive_packets"`         // 同期間の受信パケット数。
	MaintenanceMS        float64             `json:"maintenance_ms"`                    // 保守処理（タイムアウト・再送など）の所要時間（ms）。
	InputMS              float64             `json:"input_resolution_ms"`               // 入力の取り出しの所要時間（ms）。
	MovementMS           float64             `json:"movement_ms"`                       // 移動計算の所要時間（ms）。
	UpdateMS             float64             `json:"history_combat_rules_ms"`           // 履歴記録・戦闘・試合ルールの所要時間（ms）。
	BuildMS              float64             `json:"snapshot_build_ms"`                 // スナップショット構築の所要時間（ms）。
	EncodeMS             float64             `json:"snapshot_encode_ms"`                // スナップショット符号化の所要時間（ms）。
	SendMS               float64             `json:"snapshot_dispatch_ms"`              // スナップショット送信の所要時間（ms）。
	UDPMS                float64             `json:"udp_write_ms_inclusive"`            // UDP 書き込みの所要時間（ms、他段階の内数）。
	MaxWriteMS           float64             `json:"max_udp_write_ms"`                  // 最も遅かった UDP 書き込み1回の時間（ms）。
	MaxWriteClient       uint32              `json:"max_udp_write_client"`              // その書き込みの送信先クライアントID。
	MaxWriteKind         protocol.PacketType `json:"max_udp_write_type"`                // その書き込みのパケット種別。
	OmittedPlayers       int                 `json:"snapshot_omitted_players"`          // スナップショットから省いたプレイヤー数。
	GCEndingMS           float64             `json:"gc_cycles_ending_in_tick_ms"`       // この Tick 中に終わった GC の停止時間（ms）。
	Events               []metricEvent       `json:"recent_events"`                     // 直近のセッションイベント。
}

// detailedMetrics は Tick ごとの段階別所要時間を集める詳細診断。
type detailedMetrics struct {
	latenessSamples                      metricSamples               // Tick 開始遅れの標本（ms）。
	lateStarts, overdueStarts            uint64                      // 開始が遅れた Tick 数、1 Tick 以上遅れた Tick 数。
	lastSessionEvent                     *metricEvent                // 直近のセッションイベント。
	clients                              map[uint32]*simulatedClient // クライアントごとの移動シミュレーション集計。
	started                              time.Time                   // 計測開始時刻。
	current                              tickDiagnostic              // 計測中の Tick の診断。
	inFixed                              bool                        // 固定更新の処理中なら true。
	stage                                string                      // 処理中の段階名。
	stageAt                              time.Time                   // 現在の段階に入った時刻。
	lateness                             time.Duration               // 今回の Tick の開始遅れ。
	receiveMS, receiveAggregationMS      float64                     // 前回 Tick 後から累積した受信処理・入力集約の時間（ms）。
	receivePackets                       int                         // 前回 Tick 後から累積した受信パケット数。
	receive                              metricSamples               // Tick あたりの受信処理時間の標本。
	aggregation                          metricSamples               // Tick あたりの入力集約時間の標本。
	input, movement, update, maintenance metricSamples               // 入力・移動・更新・保守の各段階の所要時間の標本。
	fixedAll, fixedWarmup                metricSamples               // 固定更新全体（立ち上がり含む）と立ち上がり期間のみの所要時間の標本。
	allMax, steadyMax                    *tickDiagnostic             // 立ち上がり含む／除くそれぞれで最も遅かった Tick。
	slow                                 []tickDiagnostic            // 予算を超えた遅い Tick の記録（上限 metricSlowTickCapacity）。
	slowCount, steadyOverBudget          uint64                      // 遅い Tick の総数、立ち上がり後に予算を超えた Tick 数。
	events                               []metricEvent               // セッションイベントのリングバッファ。
	eventCount                           uint64                      // これまでのセッションイベントの総数。
}

// simulatedClient はクライアントごとの移動シミュレーション集計。
type simulatedClient struct {
	MovementTicks uint64     `json:"movement_ticks"` // 移動計算を行った Tick 数。
	NewInputs     uint64     `json:"new_inputs"`     // 新規入力を適用した回数。
	LastSequence  uint32     `json:"last_sequence"`  // 最後に適用した入力連番。
	Position      [3]float32 `json:"last_position"`  // 最後の位置。
}

// metricSimulation はプレイヤー1人の移動計算1回分をクライアント別の集計に加える。
func (server *Server) metricSimulation(peer *session, hasNewInput bool) {
	if server.metrics == nil {
		return
	}
	if !server.metrics.active(metricNow()) {
		return
	}
	detail := server.metrics.detail
	client := detail.clients[peer.id]
	if client == nil {
		if len(detail.clients) >= metricClientCapacity {
			return
		}
		client = &simulatedClient{}
		detail.clients[peer.id] = client
	}
	client.MovementTicks++
	client.Position = peer.motion.Position
	if hasNewInput {
		client.NewInputs++
		client.LastSequence = peer.state.LastProcessedSequence
	}
}

// detailedReport は詳細診断の JSON 出力。
type detailedReport struct {
	BudgetMS           float64                     `json:"fixed_tick_budget_ms"`             // 固定更新1Tickの時間予算（ms）。
	BudgetOverrunRatio float64                     `json:"fixed_tick_budget_overrun_ratio"`  // 予算を超えた Tick の割合。
	Lateness           metricDistribution          `json:"tick_start_lateness_ms"`           // Tick 開始遅れの分布（ms）。
	LateStarts         uint64                      `json:"late_tick_starts"`                 // 開始が遅れた Tick 数。
	OverdueStarts      uint64                      `json:"at_least_one_tick_late_starts"`    // 1 Tick 以上遅れて始まった Tick 数。
	Clients            map[uint32]*simulatedClient `json:"simulated_clients"`                // クライアントごとの移動シミュレーション集計。
	StartedAt          time.Time                   `json:"run_started_at"`                   // 計測開始時刻。
	All                metricDistribution          `json:"fixed_including_warmup_ms"`        // 立ち上がり含む固定更新時間の分布（ms）。
	Warmup             metricDistribution          `json:"fixed_warmup_only_ms"`             // 立ち上がり期間のみの固定更新時間の分布（ms）。
	Receive            metricDistribution          `json:"receive_work_per_tick_ms"`         // Tick あたりの受信処理時間の分布（ms）。
	Aggregation        metricDistribution          `json:"receive_aggregation_per_tick_ms"`  // Tick あたりの入力集約時間の分布（ms）。
	Input              metricDistribution          `json:"input_resolution_ms"`              // 入力取り出し時間の分布（ms）。
	Movement           metricDistribution          `json:"movement_ms"`                      // 移動計算時間の分布（ms）。
	Update             metricDistribution          `json:"history_combat_rules_ms"`          // 履歴・戦闘・ルール処理時間の分布（ms）。
	Maintenance        metricDistribution          `json:"maintenance_ms"`                   // 保守処理時間の分布（ms）。
	AllMax             *tickDiagnostic             `json:"max_including_warmup"`             // 立ち上がり含めて最も遅かった Tick。
	SteadyMax          *tickDiagnostic             `json:"max_excluding_warmup"`             // 立ち上がりを除いて最も遅かった Tick。
	Slow               []tickDiagnostic            `json:"slow_ticks"`                       // 遅い Tick の記録。
	SlowCount          uint64                      `json:"slow_tick_count_including_warmup"` // 立ち上がり含む遅い Tick の総数。
	SteadyOverBudget   uint64                      `json:"slow_tick_count_excluding_warmup"` // 立ち上がりを除く遅い Tick の総数。
}

// report は詳細診断を JSON 出力用にまとめる。
func (detail *detailedMetrics) report() detailedReport {
	ratio := float64(0)
	if detail.latenessSamples.count > 0 {
		ratio = float64(detail.steadyOverBudget) / float64(detail.latenessSamples.count)
	}
	return detailedReport{BudgetMS: milliseconds(tickInterval), BudgetOverrunRatio: ratio, Lateness: detail.latenessSamples.distribution(), LateStarts: detail.lateStarts, OverdueStarts: detail.overdueStarts, Clients: detail.clients, StartedAt: detail.started, All: detail.fixedAll.distribution(), Warmup: detail.fixedWarmup.distribution(),
		Receive: detail.receive.distribution(), Aggregation: detail.aggregation.distribution(), Input: detail.input.distribution(),
		Movement: detail.movement.distribution(), Update: detail.update.distribution(), Maintenance: detail.maintenance.distribution(),
		AllMax: detail.allMax, SteadyMax: detail.steadyMax, Slow: detail.slow, SlowCount: detail.slowCount, SteadyOverBudget: detail.steadyOverBudget}
}

// metricEvent は接続や切断の直近履歴を固定容量で保持し、遅いTickとの前後関係を調べられるようにする。
func (server *Server) metricEvent(kind string, id uint32) {
	if server.metrics == nil {
		return
	}
	detail := server.metrics.detail
	event := metricEvent{At: metricNow(), Tick: server.tick, Kind: kind, ClientID: id}
	switch kind {
	case "join_created", "confirmed", "remove":
		copy := event
		detail.lastSessionEvent = &copy
	}
	if len(detail.events) < metricEventCapacity {
		detail.events = append(detail.events, event)
	} else {
		detail.events[detail.eventCount%metricEventCapacity] = event
	}
	detail.eventCount++
}

// recentEvents は直近のセッションイベントを古い順に最大 metricRecentEvents 件返す。
func (detail *detailedMetrics) recentEvents() []metricEvent {
	count := len(detail.events)
	if count > metricRecentEvents {
		count = metricRecentEvents
	}
	events := make([]metricEvent, 0, count)
	for offset := count; offset > 0; offset-- {
		index := (detail.eventCount - uint64(offset)) % metricEventCapacity
		events = append(events, detail.events[index])
	}
	return events
}

// beginTick は固定更新1Tickの計測を始める。最初の段階は保守処理。
func (detail *detailedMetrics) beginTick(now time.Time, tick uint32, sessions int) {
	detail.current = tickDiagnostic{Tick: tick, At: now, Sessions: sessions,
		SinceStartMS: milliseconds(now.Sub(detail.started)), LatenessMS: milliseconds(detail.lateness),
		ReceiveMS: detail.receiveMS, ReceiveAggregationMS: detail.receiveAggregationMS, ReceivePackets: detail.receivePackets}
	detail.receiveMS, detail.receiveAggregationMS, detail.receivePackets = 0, 0, 0
	detail.inFixed = true
	detail.stage, detail.stageAt = "maintenance", now
}

// metricStage は計測が有効なら現在の段階を stage に切り替える。
func (server *Server) metricStage(stage string) {
	if server.metrics != nil {
		server.metrics.detail.mark(stage, metricNow())
	}
}

// mark は前の段階の経過時間を確定してから次の段階に切り替える。固定更新外の処理は含めない。
func (detail *detailedMetrics) mark(next string, now time.Time) {
	if !detail.inFixed {
		return
	}
	duration := milliseconds(now.Sub(detail.stageAt))
	switch detail.stage {
	case "maintenance":
		detail.current.MaintenanceMS += duration
	case "input_and_movement":
		detail.current.MovementMS += duration - detail.current.InputMS
	case "update":
		detail.current.UpdateMS += duration
	case "snapshot_build":
		detail.current.BuildMS += duration
	case "snapshot_encode":
		detail.current.EncodeMS += duration
	case "snapshot_send":
		detail.current.SendMS += duration
	case "combat_event_send":
		detail.current.CombatMS += duration
	}
	detail.stage, detail.stageAt = next, now
}

// received は受信処理1回分の時間とパケット数を次の Tick の診断へ加える。
func (detail *detailedMetrics) received(started time.Time) {
	detail.receiveMS += milliseconds(metricSince(started))
	detail.receivePackets++
}

// wrote は UDP 書き込み1回分の時間を現在の Tick の診断へ加え、最も遅い書き込みを記録する。
func (detail *detailedMetrics) wrote(started, ended time.Time, id uint32, kind protocol.PacketType) {
	if !detail.inFixed {
		return
	}
	duration := milliseconds(ended.Sub(started))
	detail.current.UDPWrites++
	detail.current.UDPMS += duration
	if duration > detail.current.MaxWriteMS {
		detail.current.MaxWriteMS, detail.current.MaxWriteClient, detail.current.MaxWriteKind = duration, id, kind
	}
}

// endTick はウォームアップを区別して集計し、最大値や遅いTickに限って周辺イベントを保持する。
func (detail *detailedMetrics) endTick(now time.Time, metrics *performanceMetrics) {
	detail.mark("done", now)
	detail.inFixed = false
	record := detail.current
	record.LastSessionEvent = detail.lastSessionEvent
	record.EndedAt = now
	record.FixedMS = milliseconds(now.Sub(record.At))
	record.Warmup = !metrics.active(record.At)
	detail.fixedAll.observe(record.FixedMS)
	if record.Warmup {
		detail.fixedWarmup.observe(record.FixedMS)
	} else {
		metrics.fixed.observe(record.FixedMS)
		metrics.deliveryWrites.observe(float64(record.UDPWrites))
		if record.SnapshotRecipients > 0 {
			metrics.deliveryTickWrites.observe(float64(record.UDPWrites))
			metrics.deliveryRecipients.observe(float64(record.SnapshotRecipients))
		}
		lateMS := record.LatenessMS
		if lateMS < 0 {
			lateMS = 0
		}
		detail.latenessSamples.observe(lateMS)
		if lateMS > 0 {
			detail.lateStarts++
		}
		if lateMS >= milliseconds(tickInterval) {
			detail.overdueStarts++
		}
		detail.receive.observe(record.ReceiveMS)
		detail.aggregation.observe(record.ReceiveAggregationMS)
		detail.maintenance.observe(record.MaintenanceMS)
		detail.input.observe(record.InputMS)
		detail.movement.observe(record.MovementMS)
		detail.update.observe(record.UpdateMS)
		if record.FixedMS > milliseconds(tickInterval) {
			detail.steadyOverBudget++
		}
	}
	isSlow := record.FixedMS > milliseconds(tickInterval)
	if isSlow {
		// 遅いtickだけ終了後にGC履歴を採る。この採取時間はfixed_msへ加算しない。
		var memory runtime.MemStats
		runtime.ReadMemStats(&memory)
		count := uint64(memory.NumGC)
		if count > uint64(len(memory.PauseNs)) {
			count = uint64(len(memory.PauseNs))
		}
		for offset := uint64(0); offset < count; offset++ {
			index := (uint64(memory.NumGC) - 1 - offset) % uint64(len(memory.PauseNs))
			if memory.PauseEnd[index] < uint64(record.At.UnixNano()) {
				continue
			}
			if memory.PauseEnd[index] <= uint64(now.UnixNano()) {
				record.GCEndingMS += float64(memory.PauseNs[index]) / float64(time.Millisecond)
			}
		}
	}
	isMax := detail.allMax == nil
	if !isMax {
		isMax = record.FixedMS > detail.allMax.FixedMS
	}
	isSteadyMax := false
	if !record.Warmup {
		isSteadyMax = detail.steadyMax == nil
		if !isSteadyMax {
			isSteadyMax = record.FixedMS > detail.steadyMax.FixedMS
		}
	}
	if isSlow || isMax || isSteadyMax {
		record.Events = detail.recentEvents()
	}
	if isMax {
		copy := record
		detail.allMax = &copy
	}
	if isSteadyMax {
		copy := record
		detail.steadyMax = &copy
	}
	if isSlow {
		detail.slowCount++
		if len(detail.slow) < metricSlowTickCapacity {
			detail.slow = append(detail.slow, record)
		}
	}
}

// sentDetails は送信1回分のヘッダー量や信頼配送の内訳を集計に加える。
func (metrics *performanceMetrics) sentDetails(id uint32, kind protocol.PacketType, payload []byte, address *net.UDPAddr, now time.Time) {
	if !metrics.active(now) {
		return
	}
	// ヘッダーはパケットキャプチャ値ではなく、宛先アドレス族から導く推計。
	networkBytes := uint64(48) // IPv6基本40 + UDP8。拡張ヘッダーは含まない。
	if address.IP.To4() != nil {
		networkBytes = 28
	}
	metrics.traffic.NetworkHeaderBytes += networkBytes
	metrics.byType[kind].NetworkHeaderBytes += networkBytes
	if client := metrics.clients[id]; client != nil {
		client.NetworkHeaderBytes += networkBytes
	}
	if kind != protocol.Reliable {
		return
	}
	entries, err := protocol.DecodeReliable(payload)
	if err != nil {
		return
	}
	metrics.reliableEnvelopeBytes += uint64(1 + 5*len(entries))
	for _, entry := range entries {
		metrics.reliableInnerBytes[entry.Type] += uint64(len(entry.Payload))
	}
}
