// 負荷試験クライアントの接続、入力送信と受信処理を担当するファイル。

// Package loadbot は既存 wire format の UDP クライアントを独立したソケットで駆動する。
package loadbot

import (
	"context"
	cryptorand "crypto/rand"
	"encoding/binary"
	"fmt"
	"math"
	"math/rand"
	"net"
	"sync"
	"time"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
)

// MaxBots は一度の負荷試験で起動できるボット数の上限。
const MaxBots = 100

// commandInterval は入力コマンドを送る間隔（60Hz）。
const commandInterval = time.Second / 60

// handshakeInterval は HandshakeAck が届くまで Handshake を再送する間隔。
const handshakeInterval = 500 * time.Millisecond

// redundantInputs は欠落対策として1パケットに重ねて送る直近の入力数。
const redundantInputs = 3

// Admission supplies one lobby-approved endpoint and credential in memory only.
// Joined runs only after a validated UDP HandshakeAck. Close always releases
// uncompleted lobby reservations; successful transfers retain their admission.
type Admission struct {
	Address string                      // 接続先バトルサーバーの UDP アドレス。
	Name    string                      // ロビーが確定した表示名。
	Ticket  [16]byte                    // ロビーが発行した入場チケット。
	Joined  func(context.Context) error // HandshakeAck 受信後にロビーへ入場完了を伝える処理。
	Close   func()                      // ロビー側の予約を解放する処理。
}

// Config は負荷時間、接続の増加間隔、射撃パターンを指定する。Warmupは定常時の集計開始前の時間。
type Config struct {
	// 各接続の所有goroutineから値のコピーを渡す。受け手は複数接続から同時に呼ばれる。
	OnProgress func(Progress) `json:"-"`
	// Acquire is optional; nil preserves the standalone loadbot path.
	Acquire            func(context.Context, int) (*Admission, error) `json:"-"`
	PreparationTimeout time.Duration                                  // Acquire 使用時に、入場許可を得てから接続完了までに許す時間。
	PlayMatch          bool
	FreeForAll         bool                // 個人戦はチーム情報の通知がないため、試合指定時に明示する。
	Terrains           map[uint64]*PlayMap `json:"-"` // 複数試合の参加応答を照合する読み取り専用の地形一覧。
	Terrain            *PlayMap            `json:"-"`

	SnapshotDelta bool          // 差分スナップショットを使うか（現行プロトコルでは常に true に上書き）。
	EventMode     string        // 戦闘イベントの形式（quantized のみ対応）。
	FireMode      string        // 射撃の仕方（random: 乱数で射撃、duty: 周期と割合で射撃）。
	FireRate      float64       // duty 時の射撃回数（回/秒、0〜60）。
	FireDuty      float64       // duty 時に1周期のうち射撃する割合（0〜1）。
	FireCycle     time.Duration // duty 時の射撃周期。
	Address       string        // 接続先バトルサーバーの UDP アドレス（Acquire 未使用時）。
	Bots          int           // 起動するボット数（1〜MaxBots）。
	Duration      time.Duration // 負荷をかける時間。
	Warmup        time.Duration // 集計から除外する立ち上がり時間。
	Ramp          time.Duration // ボットを1体ずつ起動する間隔。
	Seed          int64         // 乱数の種（ボットの動きを再現可能にする）。
}

// BotResult はボット1体分の計測結果（JSON 出力）。
type BotResult struct {
	MeasuredSeconds      float64   `json:"measured_seconds"`                    // 集計した時間（秒）。
	Transferred          bool      `json:"lobby_transferred,omitempty"`         // ロビー経由でバトルサーバーへ移ったなら true。
	SnapshotAckBytes     uint64    `json:"snapshot_ack_extension_bytes"`        // 送った受領確認拡張の合計 byte。
	DeltaPages           uint64    `json:"delta_pages_restored"`                // 復元できた差分スナップショットのページ数。
	DeltaFailures        uint64    `json:"delta_restore_failures"`              // 差分スナップショットの復元に失敗した回数。
	DeltaFailuresSteady  uint64    `json:"delta_restore_failures_after_warmup"` // 立ち上がり後の復元失敗回数。
	DeltaHistoryBytes    uintptr   `json:"delta_history_bytes"`                 // 差分履歴1つ分のメモリ量（byte）。
	JoinedAt             time.Time `json:"joined_at"`                           // 入場した時刻。
	AllDefinitionsAt     time.Time `json:"all_definitions_at"`                  // 全スロットの定義が揃った時刻。
	AllDefinitionsMS     float64   `json:"all_definitions_after_join_ms"`       // 入場から全定義が揃うまでの時間（ms）。
	MissingUnknown       uint64    `json:"missing_definition_unknown"`          // 定義の欠落: 未知のスロット。
	MissingGeneration    uint64    `json:"missing_definition_generation"`       // 定義の欠落: 世代の不一致。
	MissingInactive      uint64    `json:"missing_definition_inactive"`         // 定義の欠落: 解放済みスロット。
	MissingOther         uint64    `json:"missing_definition_other"`            // 定義の欠落: その他の理由。
	MissingAfterWarmup   uint64    `json:"missing_baselines_after_warmup"`      // 立ち上がり後に差分基準が見つからなかった回数。
	UniquePublicSlots    int       `json:"unique_public_slots"`                 // 一度でも公開状態を受け取ったスロット数。
	PublicRecordsApplied uint64    `json:"public_records_applied"`              // 適用した公開状態レコード数。
	MissingBaselines     uint64    `json:"missing_baselines"`                   // 差分基準が見つからなかった回数。
	DefinitionsReceived  uint64    `json:"definitions_received"`                // 受信したスロット定義の件数。
	PlayerNamesReceived  uint64    `json:"player_names_received"`               // 受信した表示名の件数。
	FireRequests         uint64    `json:"fire_requests"`                       // 射撃ボタンを押した入力の数。
	DamageDealt          uint32    `json:"damage_dealt,omitempty"`
	Kills                uint16    `json:"personal_kills,omitempty"`
	RingMoves            uint32    `json:"ring_move_decisions,omitempty"`
	RingProgressMeters   float64   `json:"ring_inward_meters,omitempty"`
	Index                int       `json:"index"`                         // ボットの番号。
	ClientID             uint32    `json:"client_id"`                     // 割り当てられたクライアントID。
	Joined               bool      `json:"joined"`                        // 入場できたなら true。
	Snapshots            uint64    `json:"snapshots"`                     // 受信したスナップショット数。
	Commands             uint64    `json:"command_packets"`               // 送った入力パケット数。
	ShotTraces           uint64    `json:"shot_traces"`                   // 受信した弾道イベント数。
	OwnShotTraces        uint64    `json:"own_shot_traces"`               // 計測中に受信した本人の確定弾道。
	OwnPlayerHits        uint64    `json:"own_player_hits"`               // 本人の確定弾道のうちプレイヤーに当たった数。
	DamageEvents         uint64    `json:"damage_events"`                 // 受信したダメージイベント数。
	KillEvents           uint64    `json:"kill_events"`                   // 受信した撃破イベント数。
	ReceivedBytes        uint64    `json:"received_udp_bytes"`            // 受信した UDP の合計 byte。
	ReceivedPackets      uint64    `json:"received_packets"`              // 受信パケット数。
	MaxDatagram          int       `json:"max_udp_datagram_bytes"`        // 受信した最大データグラムサイズ（byte）。
	LastProcessed        uint32    `json:"last_processed_input_sequence"` // サーバーが最後に適用した入力連番。
	LastSnapshotAgeMS    int64     `json:"last_snapshot_age_ms"`          // 終了時点で最後のスナップショットからの経過時間（ms）。
	InvalidPackets       uint64    `json:"invalid_packets"`               // 解釈できなかったパケット数。
	Error                string    `json:"error,omitempty"`               // ボットが止まった原因のエラー。
}

// Result は負荷試験全体の結果（JSON 出力）。
type Result struct {
	Requested       int         `json:"requested"`        // 起動を要求したボット数。
	Joined          int         `json:"joined"`           // 入場できたボット数。
	Unjoined        int         `json:"unjoined"`         // 入場できなかったボット数。
	MeasuredSeconds float64     `json:"measured_seconds"` // ボットの中で最長の集計時間（秒）。
	Seed            int64       `json:"seed"`             // 使用した乱数の種。
	Bots            []BotResult `json:"bots"`             // ボットごとの結果。
}

// Run は期限内に接続・入力・受信・Reliable ACK を継続する。サーバー状態には直接触らない。
func Run(ctx context.Context, config Config) (Result, error) {
	if config.PlayMatch && config.Terrain == nil && len(config.Terrains) == 0 {
		return Result{}, fmt.Errorf("match bots require a navigation map")
	}
	config.SnapshotDelta = true // Mandatory in the current protocol.
	if config.EventMode == "" {
		config.EventMode = "quantized"
	}
	if config.EventMode != "quantized" {
		return Result{}, fmt.Errorf("invalid event mode")
	}
	if config.SnapshotDelta {
		if config.EventMode != "quantized" {
			return Result{}, fmt.Errorf("snapshot delta requires quantized combat events")
		}
	}
	if config.FireMode == "" {
		config.FireMode = "random"
	}
	if config.FireMode != "random" && config.FireMode != "duty" {
		return Result{}, fmt.Errorf("invalid fire mode")
	}
	if config.FireMode == "duty" {
		if math.IsNaN(config.FireRate) || math.IsInf(config.FireRate, 0) || config.FireRate <= 0 || config.FireRate > 60 {
			return Result{}, fmt.Errorf("fire rate must be finite, 0 < rate <= 60")
		}
		if math.IsNaN(config.FireDuty) || config.FireDuty < 0 || config.FireDuty > 1 {
			return Result{}, fmt.Errorf("fire duty must be 0..1")
		}
		if config.FireCycle <= 0 {
			return Result{}, fmt.Errorf("fire cycle must be positive")
		}
	}
	if config.Bots < 1 {
		return Result{}, fmt.Errorf("bots must be 1..%d", MaxBots)
	}
	if config.Bots > MaxBots {
		return Result{}, fmt.Errorf("bots must be 1..%d", MaxBots)
	}
	if config.Warmup < 0 {
		return Result{}, fmt.Errorf("warmup cannot be negative")
	}
	if config.Duration <= config.Warmup {
		return Result{}, fmt.Errorf("duration must exceed warmup")
	}
	if config.Ramp < 0 {
		return Result{}, fmt.Errorf("ramp cannot be negative")
	}
	if config.Bots > 1 && config.Ramp > (config.Duration-1)/time.Duration(config.Bots-1) {
		return Result{}, fmt.Errorf("ramp must start all bots before duration")
	}
	var address *net.UDPAddr
	var err error
	runDuration := config.Duration
	if config.Acquire == nil {
		address, err = net.ResolveUDPAddr("udp", config.Address)
		if err != nil {
			return Result{}, err
		}
	} else {
		if config.PreparationTimeout <= 0 {
			return Result{}, fmt.Errorf("preparation timeout must be positive")
		}
		// Lobby cold-start and ramp do not consume each bot's battle duration.
		rampWindow := config.Ramp * time.Duration(config.Bots-1)
		if config.PreparationTimeout > time.Duration(1<<63-1)-config.Duration-rampWindow {
			return Result{}, fmt.Errorf("run duration overflow")
		}
		runDuration += config.PreparationTimeout + rampWindow
	}
	started := time.Now()
	ctx, cancel := context.WithTimeout(ctx, runDuration)
	defer cancel()
	result := Result{Requested: config.Bots, Seed: config.Seed, Bots: make([]BotResult, config.Bots)}
	var group sync.WaitGroup
	for index := range result.Bots {
		group.Add(1)
		go func(index int) {
			defer group.Done()
			// 各結果スロットと接続状態は一つの goroutine だけが所有し、終了後に集計する。
			result.Bots[index] = runBot(ctx, config, address, index, started)
		}(index)
	}
	group.Wait()
	result.MeasuredSeconds = math.Max(0, time.Since(started).Seconds()-config.Warmup.Seconds())
	for _, bot := range result.Bots {
		if bot.Joined {
			result.Joined++
		}
	}
	if config.Acquire != nil {
		// Managed clients start independently after transfer; the aggregate window
		// is the longest completed observation, not cold-start/ramp wall time.
		result.MeasuredSeconds = 0
		for _, bot := range result.Bots {
			result.MeasuredSeconds = math.Max(result.MeasuredSeconds, bot.MeasuredSeconds)
		}
	}
	result.Unjoined = result.Requested - result.Joined
	return result, nil
}

// bot は1接続の通信・入力履歴・受信状態を所有する。別のbotとはソケットも乱数も共有しない。
type bot struct {
	lastNameRequest time.Time
	nameRequests    int
	play            matchBot
	admission       *Admission      // ロビー経由の入場許可（単独実行時は nil）。
	battleContext   context.Context // バトル全体の期限を持つ context。
	admissionError  error           // 入場前の拒否または測定応答の送信失敗。

	deltaHistory        *snapshots.History                             // 差分スナップショットの受信履歴。
	publicEver          [protocol.MaxWireSlots]bool                    // スロットごとに一度でも公開状態を受け取ったか。
	ownSequence         uint16                                         // 本人状態の最新の入力確認番号（16bit）。
	hasOwnSequence      bool                                           // ownSequence が有効なら true。
	definitions         [protocol.MaxWireSlots]protocol.SlotDefinition // スロットごとの受信済み定義。
	publicStates        [protocol.MaxWireSlots]protocol.PublicState    // スロットごとの最新の公開状態。
	publicTicks         [protocol.MaxWireSlots]uint32                  // スロットごとに公開状態を受け取ったTick。
	publicKnown         [protocol.MaxWireSlots]bool                    // スロットごとに publicStates が有効か。
	baselineRequest     *byte                                          // 送る予定の完全スナップショット要求（nil なら不要）。
	lastBaselineRequest time.Time                                      // 最後に完全スナップショット要求を送った時刻（1秒に1回に制限）。
	config              Config                                         // 負荷試験の設定。
	started             time.Time                                      // ボットを起動した時刻。
	firePhase           time.Duration                                  // duty 射撃の周期をボットごとにずらすオフセット。
	nextFire            time.Time                                      // 次に射撃できる時刻。
	connection          *net.UDPConn                                   // バトルサーバーとの UDP ソケット。
	result              BotResult                                      // このボットの計測結果。
	random              *rand.Rand                                     // ボット専用の乱数。
	reliable            protocol.ReliableChannel                       // 信頼配送チャネル。
	join                []byte                                         // 送信する Handshake 本文。
	history             []protocol.Command                             // 重ねて送る直近の入力（最大 redundantInputs 件）。
	sequence            uint32                                         // 入力の連番。
	epoch               byte                                           // サーバーから受け取った試合の世代。入力に付けて送る。
	tick                uint32                                         // 最後に受け取ったサーバーTick。
	tickAt              time.Time                                      // tick を受け取った時刻。現在Tickの推定に使う。
	lastSnapshot        time.Time                                      // 最後にスナップショットを受け取った時刻。
	viewDelay           float32                                        // 入力に付ける表示遅れ（Tick）。サーバーの補間遅延設定から求める。
	yaw, pitch          float32                                        // 現在の視点角（度）。
	move                [3]float32                                     // 現在の移動入力。
	measureAt           time.Time                                      // 集計を始める時刻（立ち上がり後）。
}

// runBot はボット1体を起動順の遅延後に接続させ、期限まで送受信を続けて結果を返す。
func runBot(ctx context.Context, config Config, address *net.UDPAddr, index int, started time.Time) BotResult {
	client := bot{result: BotResult{Index: index, LastSnapshotAgeMS: -1, AllDefinitionsMS: -1}, random: rand.New(rand.NewSource(config.Seed + int64(index))),
		viewDelay: 6, measureAt: started.Add(config.Warmup), config: config, started: started}
	if config.OnProgress != nil {
		// 予約とソケットの解放が終わった後で最終状態を通知する。
		defer client.publishProgress(true)
	}
	if config.FireCycle > 0 {
		client.firePhase = time.Duration(index) * config.FireCycle / time.Duration(config.Bots)
	}
	// 接続を徐々に増やし、同時 Handshake のバーストと定常負荷を分ける。
	timer := time.NewTimer(time.Until(started.Add(time.Duration(index) * config.Ramp)))
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return client.result
	case <-timer.C:
	}
	client.battleContext = ctx
	if config.Acquire != nil {
		prepareContext, cancel := context.WithTimeout(ctx, config.PreparationTimeout)
		defer cancel()
		ctx = prepareContext
		admission, err := config.Acquire(ctx, index)
		if err != nil {
			client.result.Error = err.Error()
			return client.result
		}
		if admission != nil && admission.Close != nil {
			defer admission.Close()
		}
		if admission == nil || admission.Joined == nil || admission.Close == nil {
			client.result.Error = "invalid bot admission"
			return client.result
		}
		client.admission = admission
		address, err = net.ResolveUDPAddr("udp", admission.Address)
		if err != nil {
			client.result.Error = "invalid assigned UDP endpoint"
			return client.result
		}
		client.measureAt = time.Time{}.AddDate(9999, 0, 0)
	}
	connection, err := net.DialUDP("udp", nil, address)
	if err != nil {
		client.result.Error = err.Error()
		return client.result
	}
	client.connection = connection
	defer connection.Close()
	if client.admission != nil {
		defer func() {
			if client.result.Joined {
				_ = client.send(protocol.Disconnect, []byte{1})
			}
		}()
		client.join, err = admissionPayload(index, client.admission)
	} else {
		client.join, err = joinPayload(index)
	}
	if err == nil {

		binary.BigEndian.PutUint16(client.join, protocol.QuantizedProtocolVersion)

		err = client.loop(ctx)
	}
	if err != nil {
		client.result.Error = err.Error()
	}
	if client.admission == nil || client.result.Transferred {
		client.result.MeasuredSeconds = math.Max(0, time.Since(client.measureAt).Seconds())
	}
	if !client.lastSnapshot.IsZero() {
		client.result.LastSnapshotAgeMS = time.Since(client.lastSnapshot).Milliseconds()
	}
	return client.result
}

// joinPayload はbotごとに名前と乱数のnonceを用意し、通常のJoin形式で参加する。
func joinPayload(index int) ([]byte, error) {
	name := fmt.Sprintf("loadbot-%03d", index)
	payload := make([]byte, 28+len(name))
	binary.BigEndian.PutUint16(payload, protocol.ProtocolVersion)
	payload[2] = byte(len(name))
	copy(payload[3:], name)
	offset := 3 + len(name)
	if _, err := cryptorand.Read(payload[offset : offset+16]); err != nil {
		return nil, err
	}
	payload[offset+16] = 1
	binary.BigEndian.PutUint64(payload[offset+17:], uint64(index+1))
	return payload, nil
}

// send は現在の信頼配送 ACK を付けてパケットを1つ送る。
func (client *bot) send(kind protocol.PacketType, payload []byte) error {
	packet, err := protocol.EncodePacket(protocol.Packet{Type: kind, Ack: client.reliable.Ack(), Payload: payload})
	if err != nil {
		return err
	}
	_, err = client.connection.Write(packet)
	return err
}

// loop は参加前の再試行と参加後の入力送信を、受信処理と同じ接続上で進める。
func (client *bot) loop(ctx context.Context) error {
	buffer := make([]byte, 65536)
	transferred := client.admission == nil
	nextSend := time.Now()
	var nextReport time.Time
	for ctx.Err() == nil {
		now := time.Now()
		if client.config.OnProgress != nil {
			if !now.Before(nextReport) {
				client.publishProgress(false)
				nextReport = now.Add(250 * time.Millisecond)
			}
		}
		if !now.Before(nextSend) {
			if client.result.Joined {
				if err := client.sendCommand(now); err != nil {
					return err
				}
				nextSend = nextSend.Add(commandInterval)
			} else {
				if err := client.send(protocol.Handshake, client.join); err != nil {
					return err
				}
				nextSend = now.Add(handshakeInterval)
			}
			// 遅延した生成器が未生成の過去入力を一度に送って負荷を偽装しない。
			if !nextSend.After(now) {
				nextSend = now.Add(commandInterval)
			}
		}
		deadline := nextSend
		if limit, ok := ctx.Deadline(); ok {
			if limit.Before(deadline) {
				deadline = limit
			}
		}
		if err := client.connection.SetReadDeadline(deadline); err != nil {
			return err
		}
		size, err := client.connection.Read(buffer)
		if err != nil {
			if failure, ok := err.(net.Error); ok {
				if failure.Timeout() {
					continue
				}
			}
			return err
		}
		now = time.Now()
		if !now.Before(client.measureAt) {
			client.result.ReceivedBytes += uint64(size)
			client.result.ReceivedPackets++
			if size > client.result.MaxDatagram {
				client.result.MaxDatagram = size
			}
		}
		packet, err := protocol.DecodePacket(buffer[:size])
		if err != nil {
			client.result.InvalidPackets++
			continue
		}
		if packet.Type == protocol.Reliable {
			entries, err := client.reliable.Receive(packet.Payload)
			if err != nil {
				client.result.InvalidPackets++
				continue
			}
			for _, entry := range entries {
				client.message(entry.Type, entry.Payload, now)
			}
			if err = client.send(protocol.ReliableAck, nil); err != nil {
				return err
			}
		} else {
			client.message(packet.Type, packet.Payload, now)
		}
		if client.admissionError != nil {
			return client.admissionError
		}
		if client.result.Joined && !transferred {
			if err := client.admission.Joined(ctx); err != nil {
				return err
			}
			transferred = true
			client.result.Transferred = true
			now = time.Now()
			client.started = now
			client.measureAt = now.Add(client.config.Warmup)
			battleCtx, cancelBattle := context.WithTimeout(client.battleContext, client.config.Duration)
			defer cancelBattle()
			ctx = battleCtx
		}
		if client.play.wrongMap {
			_ = client.send(protocol.Disconnect, []byte{1})
			return fmt.Errorf("assigned battle map does not match the bot navigation map")
		}
		if transferred && client.play.finished {
			return nil
		}
		if packet.Type == protocol.HandshakeAck {
			nextSend = now
		}
	}
	if !transferred {
		return fmt.Errorf("battle admission timed out or cancelled")
	}
	return nil
}

// message は受信したパケットを種類ごとに処理し、計測値を更新する。
func (client *bot) message(kind protocol.PacketType, payload []byte, now time.Time) {
	measured := !now.Before(client.measureAt)
	switch kind {
	case protocol.Ping:
		if client.result.Joined {
			return
		}
		if len(payload) != 8 {
			client.result.InvalidPackets++
			return
		}
		// DialUDPで接続した対戦先の入場測定に、不透明な照合値をそのまま返す。
		client.admissionError = client.send(protocol.Pong, payload)
	case protocol.Reject:
		if client.result.Joined {
			return
		}
		if len(payload) != 11 {
			client.result.InvalidPackets++
			return
		}
		if binary.BigEndian.Uint16(payload[1:3]) == 0 {
			client.result.InvalidPackets++
			return
		}
		if payload[0] < 1 {
			client.result.InvalidPackets++
			return
		}
		if payload[0] > 4 {
			client.result.InvalidPackets++
			return
		}
		client.admissionError = fmt.Errorf("battle admission rejected: reason=%d", payload[0])
		if payload[0] == 4 {
			client.admissionError = fmt.Errorf("battle admission rejected: high latency")
		}
	case protocol.SnapshotEvents:
		if len(payload) == 0 {
			client.result.InvalidPackets++
			return
		}
		if payload[0] != protocol.DeltaSnapshotEventsFormat {
			client.result.InvalidPackets++
			return
		}
		snapshot, events, err := protocol.DecodeSnapshotEvents(payload)
		if err != nil {
			client.result.InvalidPackets++
			return
		}
		client.message(protocol.QuantizedSnapshot, snapshot, now)
		client.message(protocol.CombatEvents, events, now)
	case protocol.EntityDefinitions:
		definitions, err := protocol.DecodeSlotDefinitions(payload)
		if err != nil {
			client.result.InvalidPackets++
			return
		}
		for _, definition := range definitions {
			client.result.DefinitionsReceived++
			previous := client.definitions[definition.Slot]
			if definition.Generation < previous.Generation {
				continue
			}
			if definition.Scoped {
				if previous.Scoped {
					if int32(definition.EffectiveTick-previous.EffectiveTick) < 0 {
						continue
					}
				}
				if definition.EffectiveTick != previous.EffectiveTick {
					client.publicKnown[definition.Slot] = false
				}
			}
			if !definition.Active {
				client.publicKnown[definition.Slot] = false
			}
			if definition.Generation != previous.Generation {
				client.publicKnown[definition.Slot] = false
			}
			client.definitions[definition.Slot] = definition
		}
		client.observeDefinitionCompletion(now)
	case protocol.PlayerMetadata:
		if _, _, err := protocol.DecodePlayerMetadata(payload); err != nil {
			client.result.InvalidPackets++
		}
	case protocol.PlayerIdentity:
		stream, _, identities, err := protocol.DecodePlayerIdentities(payload)
		if err != nil || client.deltaHistory == nil || stream != client.deltaHistory.StreamID {
			client.result.InvalidPackets++
		} else {
			client.result.PlayerNamesReceived += uint64(len(identities))
		}
	case protocol.QuantizedSnapshot:
		client.deltaSnapshot(payload, now)

		// 同tickの別パケットもエンティティ単位で受ける。自分専用部は一度だけ適用する。

	case protocol.QuantizedShotTrace:
		trace, err := protocol.DecodeQuantizedTrace(payload)
		if err != nil {
			client.result.InvalidPackets++
			return
		}
		definition := client.definitions[trace.Slot]
		if !definition.Active {
			return
		}
		if definition.Generation == trace.Generation {
			if measured {
				client.result.ShotTraces++
				if definition.ClientID == client.result.ClientID {
					client.result.OwnShotTraces++
					if trace.Kind == 2 {
						client.result.OwnPlayerHits++
					}
				}
			}
		}
	case protocol.CombatEvents:
		bundleTick, events, err := protocol.DecodeCombatEvents(payload)
		if err != nil {
			client.result.InvalidPackets++
			return
		}
		for _, event := range events {
			if event.Type == protocol.QuantizedShotTrace {
				trace, err := protocol.DecodeQuantizedTrace(event.Payload)
				if err != nil {
					client.result.InvalidPackets++
					return
				}
				definition := client.definitions[trace.Slot]
				if definition.Scoped {
					// 射撃tickは巻き戻し時刻。AOI区間は配信束のtickで判定する。
					if int32(bundleTick-definition.EffectiveTick) < 0 {
						continue
					}
				}
			}
			client.message(event.Type, event.Payload, now)
		}
	case protocol.HandshakeAck:
		// 再試行への遅延 ACK で、受信済み Snapshot の時計や接続 ID を巻き戻さない。
		if client.result.Joined {
			return
		}
		if client.config.SnapshotDelta {
			var stream uint64
			var err error
			payload, stream, err = protocol.SplitDeltaJoinAck(payload)
			if err != nil {
				client.result.InvalidPackets++
				return
			}
			client.deltaHistory = &snapshots.History{StreamID: stream}
		}
		if len(payload) < 17 {
			client.result.InvalidPackets++
			return
		}
		if len(payload) != 17+int(payload[8]) {
			client.result.InvalidPackets++
			return
		}
		id := binary.BigEndian.Uint32(payload)
		if id < 2 {
			client.result.InvalidPackets++
			return
		}
		if client.config.PlayMatch {
			fingerprint := binary.BigEndian.Uint64(payload[9+int(payload[8]):])
			if client.config.Terrains != nil {
				client.config.Terrain = client.config.Terrains[fingerprint]
			}
			if client.config.Terrain == nil || client.config.Terrain.Fingerprint != fingerprint {
				client.play.wrongMap = true
				return
			}
		}
		client.result.ClientID = id
		client.result.Joined = true
		client.result.JoinedAt = now
		client.observeDefinitionCompletion(now)
		client.tick = binary.BigEndian.Uint32(payload[4:])
		client.tickAt = now
	case protocol.RuntimeSettings:
		if len(payload) == 16 {
			client.viewDelay = float32(binary.BigEndian.Uint32(payload[8:])) * 60 / 1000
		}
	case protocol.MatchModeStatus:
		if client.config.PlayMatch && client.deltaHistory != nil {
			client.readPlayStatus(payload)
		}

	case protocol.DamageApplied:
		if client.config.PlayMatch && client.play.view.mode != 5 && len(payload) == 26 && binary.BigEndian.Uint32(payload[4:8]) == client.result.ClientID {
			client.result.DamageDealt += uint32(binary.BigEndian.Uint16(payload[24:]))
		}
		if measured {
			client.result.DamageEvents++
		}
	case protocol.PlayerKilled:
		if measured {
			client.result.KillEvents++
		}
	}
}

// recordProcessed はサーバーが適用した入力番号（16bit）を記録し、確認済みの入力を再送履歴から外す。
func (client *bot) recordProcessed(sequence uint16) {
	if client.hasOwnSequence {
		if sequence != client.ownSequence {
			if !protocol.Sequence16After(sequence, client.ownSequence) {
				return
			}
		}
	}
	client.ownSequence = sequence
	client.hasOwnSequence = true
	// 送信履歴は半周未満という前提で、16bit ACKをローカル32bit入力番号へ戻す。
	expanded := client.sequence&0xffff0000 | uint32(sequence)
	if expanded > client.sequence {
		if expanded >= 1<<16 {
			expanded -= 1 << 16
		}
	}
	client.result.LastProcessed = expanded
}

// requestFire は今回の入力で射撃ボタンを押すかを決める。duty 時は周期・割合・射撃間隔に従う。
func (client *bot) requestFire(now time.Time, randomRequest bool) bool {
	if client.config.FireMode != "duty" {
		return randomRequest
	}
	phase := (now.Sub(client.started) + client.firePhase) % client.config.FireCycle
	if phase >= time.Duration(float64(client.config.FireCycle)*client.config.FireDuty) {
		return false // 周期のうち射撃しない区間にいるため撃たない。
	}
	if now.Before(client.nextFire) {
		return false // 前回の射撃から射撃間隔が経っていないため撃たない。
	}
	client.nextFire = now.Add(time.Duration(float64(time.Second) / client.config.FireRate))
	return true
}

// sendCommand は疑似的な操作入力を作り、直近の入力と受領確認を付けて送る。必要なら完全スナップショット要求も送る。
func (client *bot) sendCommand(now time.Time) error {
	// v30の名前配信は接続単位の任意機能。未対応のサーバーへの要求は5回で止める。
	if client.deltaHistory != nil && client.result.PlayerNamesReceived == 0 && client.nameRequests < 5 &&
		now.Sub(client.lastNameRequest) >= time.Second {
		request := binary.BigEndian.AppendUint64([]byte{1}, client.deltaHistory.StreamID)
		if err := client.send(protocol.PlayerIdentity, request); err != nil {
			return err
		}
		client.lastNameRequest = now
		client.nameRequests++
	}
	if client.baselineRequest != nil {
		if now.Sub(client.lastBaselineRequest) >= time.Second {
			if err := client.send(protocol.SnapshotBaselineRequest, []byte{1}); err != nil {
				return err
			}
			client.lastBaselineRequest = now
			client.baselineRequest = nil
		}
	}
	client.sequence++
	var buttons byte
	if client.config.PlayMatch {
		buttons = client.playInput(now)
	} else {
		buttons = client.loadTestInput(now)
	}
	command := protocol.Command{ClientID: client.result.ClientID, Sequence: client.sequence,
		Tick: client.tick + uint32(now.Sub(client.tickAt)/commandInterval), Move: client.move, Yaw: client.yaw,
		Pitch: client.pitch, Buttons: buttons, ViewDelayTicks: client.viewDelay, InputEpoch: client.epoch}
	return client.sendInput(command, now)
}

// loadTestInput は負荷計測用の再現可能な入力を作る。
func (client *bot) loadTestInput(now time.Time) byte {
	if client.sequence%30 == 1 {
		angle := client.random.Float64() * 2 * math.Pi
		client.move = [3]float32{float32(math.Sin(angle)), 0, float32(math.Cos(angle))}
		client.yaw = client.random.Float32()*360 - 180
		client.pitch = client.random.Float32()*60 - 30
	}
	buttons := byte(0)
	// randomでも同じ乱数を消費し、従来の移動/視点の乱数列を保つ。
	isFiring := client.requestFire(now, client.random.Intn(3) == 0)
	if isFiring {
		buttons |= 2
	}
	if client.random.Intn(4) == 0 {
		buttons |= 8
	}
	if client.random.Intn(120) == 0 {
		buttons |= 1
	}
	if client.random.Intn(240) == 0 {
		buttons |= 4
	}
	return buttons
}

// sendInput は対戦Botと計測Botで同じ入力履歴・ACK処理を使う。
func (client *bot) sendInput(command protocol.Command, now time.Time) error {
	client.history = append(client.history, command)
	if len(client.history) > redundantInputs {
		client.history = client.history[1:]
	}
	payload := encodeCommands(client.history)

	ack := protocol.SnapshotAck{}
	if client.deltaHistory != nil {
		ack.StreamID = client.deltaHistory.StreamID
		ack.Receipts = client.deltaHistory.Receipts()
	}
	var err error
	payload, err = protocol.AppendSnapshotAck(payload, ack)
	if err != nil {
		return err
	}
	if !now.Before(client.measureAt) {
		client.result.SnapshotAckBytes += uint64(10 + 5*len(ack.Receipts))
	}

	if err := client.send(protocol.PlayerCommand, payload); err != nil {
		return err
	}
	if !now.Before(client.measureAt) {
		client.result.Commands++
		if command.Buttons&2 != 0 {
			client.result.FireRequests++
		}
	}
	return nil
}

// encodeCommands は入力の列を PlayerCommand 本文（件数1B＋1件36B）に符号化する。
func encodeCommands(commands []protocol.Command) []byte {
	payload := make([]byte, 1+36*len(commands))
	payload[0] = byte(len(commands))
	for index, command := range commands {
		entry := payload[1+36*index:]
		binary.BigEndian.PutUint32(entry, command.ClientID)
		binary.BigEndian.PutUint32(entry[4:], command.Sequence)
		binary.BigEndian.PutUint32(entry[8:], command.Tick)
		for axis, position := range command.Move {
			binary.BigEndian.PutUint32(entry[12+4*axis:], math.Float32bits(position))
		}
		binary.BigEndian.PutUint32(entry[24:], math.Float32bits(command.Yaw))
		binary.BigEndian.PutUint32(entry[28:], math.Float32bits(command.Pitch))
		entry[32] = command.Buttons
		binary.BigEndian.PutUint16(entry[33:], uint16(math.Round(float64(command.ViewDelayTicks)*256)))
		entry[35] = command.InputEpoch
	}
	return payload
}
