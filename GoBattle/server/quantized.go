// 量子化された可視定義とスナップショットの送信を担当するファイル。

package server

import (
	"errors"
	"math"
	"slices"
	"time"

	"hkframework/battle/internal/snapshots"
	"hkframework/battle/protocol"
)

// definitionPageSize は一つの信頼配送に載せる定義・メタデータ・表示名の件数上限。
const definitionPageSize = 24

// wireSlot はプレイヤーに割り当てた通信上のスロットと、そのTickの量子化済み状態を保持する。
type wireSlot struct {
	definition protocol.SlotDefinition // スロットの割り当て定義。
	spawnEpoch uint32                  // 定義を作ったときのプレイヤーの復活番号。復活したら世代を進める。
	cached     protocol.PublicState    // このTickの量子化済み公開状態（キャッシュ）。
	hasCache   bool                    // cached が有効なら true。
}

// quantizedPeer は接続先ごとの定義送信・ACK待ち・可視範囲と差分履歴を保持する。
type quantizedPeer struct {
	currentAnchorEnabled bool // 現接続で最新姿勢による初回表示を要求済み。
	upgradeAnchors       bool // 対応要求より先に送った旧形式の未確認定義を一度だけ補う。

	identitiesEnabled bool                                                 // 明示的に要求した接続だけに表示名を送る。
	finalModeStatus   []byte                                               // 試合終了時の形式別状態。
	delta             *snapshotSender                                      // 差分スナップショットの送信状態（差分無効時は nil）。
	finalPayloads     [][]byte                                             // 試合終了時に信頼配送で送る最終スナップショット（未投入分）。
	interest          interestState                                        // 可視対象の選択状態。
	sent, ready       [protocol.MaxWireSlots]uint32                        // sent: スロットごとに送った定義の世代、ready: ACK 済みで使える定義の世代。
	pending           [protocol.MaxWireSlots]uint16                        // スロットごとの定義を載せた信頼配送の連番（ACK 待ち判定用）。
	meta              [protocol.MaxWireSlots]protocol.PlayerMeta           // スロットごとに最後に送ったメタデータ。
	hasMeta           [protocol.MaxWireSlots]bool                          // meta が有効なら true。
	identities        [protocol.MaxWireSlots]protocol.PlayerIdentityRecord // スロットごとに最後に送った表示名。
	lastRequest       time.Time                                            // 最後に完全スナップショット要求を受け付けた時刻（1秒に1回に制限）。
}

// 世代は同じ番号の再利用だけでなく瞬間移動でも更新し、旧位置の差分を適用させない。
func (server *Server) ensureWireSlots() error {

	if server.slotByClient == nil {
		server.slotByClient = make(map[uint32]byte)
	}
	for id, index := range server.slotByClient {
		slot := &server.wireSlots[index]
		if server.players[id] != nil {
			if server.sessions[id] != nil || server.liveRoyaleBody(server.players[id]) {
				continue
			}
			// BRの生存者以外は、再入場用の席だけを保持して表示を消す。
			if slot.definition.Active {
				if slot.definition.Generation == math.MaxUint32 {
					return protocol.ErrQuantized
				}
				slot.definition.Generation++
				slot.definition.Active = false
				slot.hasCache = false
			}
			continue
		}
		if slot.definition.Generation == math.MaxUint32 {
			return protocol.ErrQuantized
		}
		slot.definition.Generation++
		slot.definition.Active = false
		slot.definition.ClientID = 0
		slot.definition.ObjectID = 0
		slot.hasCache = false
		delete(server.slotByClient, id)
	}
	for _, id := range server.sortedPlayerIDs() {
		if server.sessions[id] == nil && !server.liveRoyaleBody(server.players[id]) {
			continue
		}
		peer := server.players[id]
		index, present := server.slotByClient[id]
		if !present {
			found := false
			for i := range server.wireSlots {
				if server.wireSlots[i].definition.ClientID == 0 {
					index = byte(i)
					found = true
					break
				}
			}
			if !found {
				return protocol.ErrQuantized
			}
			server.slotByClient[id] = index
		}
		slot := &server.wireSlots[index]
		if present {
			if slot.definition.Active {
				if slot.spawnEpoch == peer.spawnEpoch {
					// tick間の切断→再入場では、非表示化を経ず新しいObjectIDになる場合がある。
					if slot.definition.ObjectID == peer.state.ObjectID {
						continue
					}
				}
			}
		}
		if slot.definition.Generation == math.MaxUint32 {
			return protocol.ErrQuantized
		}
		anchor, err := protocol.QuantizePublic(server.playerSnapshot(peer))
		if err != nil {
			return err
		}
		slot.definition = protocol.SlotDefinition{Slot: index, Generation: slot.definition.Generation + 1, Active: true, ClientID: id, ObjectID: peer.state.ObjectID, Anchor: anchor}
		slot.spawnEpoch = peer.spawnEpoch
		slot.hasCache = false
	}
	return nil
}

// queueDefinitions は可視状態の変更とスコア情報をReliableキューへ登録する。
// 初回姿勢だけは定義から表示できる。通常レコードは従来どおり定義の受領確認を待つ。
func (server *Server) queueDefinitions(peer *session, now time.Time) error {
	if err := server.ensureDeltaPeer(peer); err != nil {
		return err
	}
	if peer.quantized == nil {
		peer.quantized = &quantizedPeer{}
	}
	state := peer.quantized
	encodeDefinitions := protocol.EncodeVisibilityDefinitions
	if state.currentAnchorEnabled {
		encodeDefinitions = protocol.EncodeCurrentVisibilityDefinitions
	}
	encodeMetadata := protocol.EncodeIdentifiedMetadata

	// 入退場のない配信では定義の作業領域を確保しない。
	var definitions []protocol.SlotDefinition
	metadata := make([]protocol.PlayerMeta, 0, protocol.MaxWireSlots)
	identities := make([]protocol.PlayerIdentityRecord, 0, protocol.MaxWireSlots)
	for index := range server.wireSlots {
		slot := &server.wireSlots[index]
		definition := slot.definition
		if definition.Generation == 0 {
			continue
		}
		// 定義を含むReliableの再送待ちが消えたとき、その世代を受領済みとみなす。
		if state.sent[index] != 0 {
			if !peer.reliable.HasPending(state.pending[index]) {
				state.ready[index] = state.sent[index]

				if !state.interest.advertised[index] {
					state.ready[index] = 0
				}

			}
		}
		changed := state.sent[index] != definition.Generation

		definition.Scoped = true
		definition.EffectiveTick = state.interest.changed[index]
		if !state.interest.visible[index] {
			definition.Active = false
		}
		if definition.Active != state.interest.advertised[index] {
			changed = true
		}
		if !definition.Active {
			// Metadata is global. Retire a newer generation even if it was never visible.
			if !state.interest.advertised[index] && !(state.hasMeta[index] && state.meta[index].Generation < definition.Generation) {
				changed = false
			}
		}

		// 接続直後に旧形式が先行した場合だけ補う。確認済みなら同じ配信で通常レコードが届く。
		upgrade := state.upgradeAnchors && definition.Active && definition.ClientID != peer.id &&
			state.ready[index] != definition.Generation
		if changed || upgrade {
			// 接続ごとのコピーだけを更新する。再入場でスポーン時の古い姿勢を送らない。
			if definition.Active && state.currentAnchorEnabled {
				if !slot.hasCache {
					return protocol.ErrQuantized
				}
				definition.Anchor = slot.cached
			}
			if definitions == nil {
				definitions = make([]protocol.SlotDefinition, 0, protocol.MaxWireSlots)
			}
			definitions = append(definitions, definition)
		}
		if !slot.definition.Active {
			continue
		}
		player := server.players[definition.ClientID]
		identity := protocol.PlayerIdentityRecord{Slot: byte(index), Generation: definition.Generation, ClientID: definition.ClientID, Name: player.name}
		if state.identitiesEnabled && state.identities[index] != identity {
			identities = append(identities, identity)
		}
		meta := protocol.PlayerMeta{Slot: byte(index), Generation: definition.Generation, Kills: player.state.Kills, Deaths: player.state.Deaths, Winner: player.state.Winner, Reloading: player.state.Reloading, Dead: player.state.LifeState != 0}

		meta.ClientID = definition.ClientID

		if player.reloadAt != 0 {
			meta.ReloadStartTick = player.reloadAt - reloadTicks
		}
		if player.state.LifeState != 0 {
			meta.DeathTick = player.deathTick
		}
		if !state.hasMeta[index] || state.meta[index] != meta {
			metadata = append(metadata, meta)
		}
	}

	state.upgradeAnchors = false
	// 最大80バイトの名前でも本文上限に収まる12件ずつ、可視定義より先に通知する。
	// 初回表示用の定義より先に、同じReliable列で名前を通知する。
	for len(identities) > 0 {
		if peer.reliable.PendingCount() >= protocol.MaxReliableBacklog-2 {
			break
		}
		count := min(len(identities), 12)
		page := identities[:count]
		payload, err := protocol.EncodePlayerIdentities(state.delta.StreamID, server.tick, page)
		if err != nil {
			return err
		}
		if err = peer.reliable.Queue(protocol.PlayerIdentity, payload); err != nil {
			return err
		}
		for _, identity := range page {
			state.identities[identity.Slot] = identity
		}
		identities = identities[count:]
	}

	// 複数のReliableページでも退場を先に適用し、受信側が一時的に上限を超えないようにする。
	slices.SortStableFunc(definitions, func(a, b protocol.SlotDefinition) int {
		if a.Active == b.Active {
			return 0
		}
		if a.Active {
			return 1
		}
		return -1
	})

	for len(definitions) > 0 {

		if peer.reliable.PendingCount() >= protocol.MaxReliableBacklog-2 {
			break
		}

		count := min(len(definitions), definitionPageSize)
		page := definitions[:count]
		payload, err := encodeDefinitions(page)
		if err != nil {
			return err
		}
		sequence, err := peer.reliable.QueueWithSequence(protocol.EntityDefinitions, payload)
		if err != nil {
			if errors.Is(err, protocol.ErrBacklog) {
				peer.deliveryFailed = true
				return nil
			}
			return err
		}
		for _, definition := range page {
			// 初回姿勢の補足だけなら最初の定義のACKで通常同期を開始できる。
			if state.sent[definition.Slot] == definition.Generation && state.interest.advertised[definition.Slot] == definition.Active {
				continue
			}
			state.sent[definition.Slot] = definition.Generation
			state.pending[definition.Slot] = sequence
			state.ready[definition.Slot] = 0

			state.interest.advertised[definition.Slot] = definition.Active
			state.interest.absolute[definition.Slot] = definition.Active

		}
		definitions = definitions[count:]
	}
	for len(metadata) > 0 {

		if peer.reliable.PendingCount() >= protocol.MaxReliableBacklog-2 {
			break
		}

		count := min(len(metadata), definitionPageSize)
		page := metadata[:count]
		payload, err := encodeMetadata(server.tick, page)
		if err != nil {
			return err
		}
		if err = peer.reliable.Queue(protocol.PlayerMetadata, payload); err != nil {
			if errors.Is(err, protocol.ErrBacklog) {
				peer.deliveryFailed = true
				return nil
			}
			return err
		}
		for _, meta := range page {
			state.meta[meta.Slot] = meta
			state.hasMeta[meta.Slot] = true
		}
		metadata = metadata[count:]
	}
	// 定義が未確認の間だけ再送する。Snapshotの受領を確認する処理ではない。
	if peer.reliable.Pending() > 0 {
		return server.flush(peer, now)
	}
	return nil
}

// buildPublicCache は各プレイヤーの公開状態を量子化してスロットにキャッシュする。値が変わっていなければ前回分を使う。
func (server *Server) buildPublicCache(ids []uint32) error {
	for _, id := range ids {
		index := server.slotByClient[id]
		slot := &server.wireSlots[index]
		current, err := protocol.QuantizePublic(server.playerSnapshot(server.players[id]))
		if err != nil {
			return err
		}
		// dirty判定はfloatではなく、丸めた後の送信値で比較する。
		if slot.hasCache {
			if slot.cached == current {
				continue
			}
		}
		slot.cached = current
		slot.hasCache = true

	}
	return nil
}

// sendQuantizedSnapshots は共通の量子化状態を準備してから、接続ごとに可視対象・定義・差分ページを作る。
// 終了時のページはReliable経路へ渡し、通常時は選択された配送方式を使う。
func (server *Server) sendQuantizedSnapshots(ids []uint32, now time.Time) error {
	split := server.delivery.Split || server.admission.mode == battleRoyale
	started := metricNow()
	server.metricStage("snapshot_build")
	if err := server.ensureWireSlots(); err != nil {
		return err
	}
	// 表示対象には回線断中のBR生存者を残すが、配送先は接続中のクライアントだけにする。
	visibleIDs := ids
	if server.admission.mode == battleRoyale && len(server.players) > len(ids) {
		visibleIDs = make([]uint32, 0, len(server.players))
		for id, body := range server.players {
			if server.sessions[id] != nil || server.liveRoyaleBody(body) {
				visibleIDs = append(visibleIDs, id)
			}
		}
	}
	if err := server.buildPublicCache(visibleIDs); err != nil {
		return err
	}
	grid := server.buildInterestGrid(visibleIDs)
	if server.metrics != nil {
		server.metrics.build.observeSince(started, server.metrics.active(started))
	}
	flags := byte(0)
	if server.started {
		flags |= 1
	}
	if server.ended {
		flags |= 2
	}
	remaining := uint32(protocol.TicksToMilliseconds(uint64(server.remainingTicks())))
	if server.managed {
		if !server.started {
			remaining = server.admission.countdownRemaining(server.milliseconds(now))
		}
	}
	for _, id := range ids {
		peer := server.sessions[id]
		if !server.peerPhaseDue(peer) {
			continue
		}
		if server.metrics != nil {
			server.metrics.detail.current.SnapshotRecipients++
		}
		if peer.quantized == nil {
			peer.quantized = &quantizedPeer{}
		}
		if err := server.ensureDeltaPeer(peer); err != nil {
			return err
		}

		interestStarted := metricNow()
		server.selectGridInterest(peer, grid)
		if server.metrics != nil {
			if server.metrics.active(interestStarted) {
				server.metrics.interestMS.observeSince(interestStarted, true)
				if server.metrics.interestUnique == nil {
					server.metrics.interestUnique = make(map[uint32]int)
				}
				count := 0
				for _, seen := range peer.quantized.interest.ever {
					if seen {
						count++
					}
				}
				server.metrics.interestUnique[id] = count
			}
		}

		if err := server.queueDefinitions(peer, now); err != nil {
			return err
		}
		if peer.deliveryFailed {
			continue
		}
		index := server.slotByClient[id]
		generation := server.wireSlots[index].definition.Generation
		own, err := protocol.QuantizeOwn(server.playerSnapshot(peer), index, generation)
		if err != nil {
			return err
		}
		order := peer.quantized.interest.order

		if server.metrics != nil {
			if server.metrics.active(now) {
				server.metrics.visibleOthers.observe(float64(len(order) - 1))
			}
		}
		records := make([][]byte, 0, len(order))
		recordSlots := make([]byte, 0, len(order))
		var reasons []string

		reasons = make([]string, 0, len(order))

		var deltaFrame *snapshots.Frame

		deltaFrame = peer.quantized.delta.Put(server.tick-1, server.epoch, snapshotNowNS())
		if deltaFrame == nil {
			return protocol.ErrQuantized
		}

		// 定義を通知し、同じ世代の受領が確認された対象だけを公開レコードに含める。
		for _, slotIndex := range order {
			slot := &server.wireSlots[slotIndex]
			interest := &peer.quantized.interest
			if !interest.advertised[slotIndex] || peer.quantized.ready[slotIndex] != slot.definition.Generation {
				continue
			}
			if !server.ended && !interest.absolute[slotIndex] && server.tick-1-interest.lastSent[slotIndex] < interest.updateInterval[slotIndex] {
				continue
			}
			record, reason, err := server.deltaRecord(peer, slotIndex, server.tick-1, deltaFrame.AtNS)
			if err != nil {
				return err
			}
			records = append(records, record)
			reasons = append(reasons, reason)

			recordSlots = append(recordSlots, slotIndex)
		}
		page := byte(0)
		for {
			encodeStarted := metricNow()
			server.metricStage("snapshot_encode")
			var payload []byte
			var count int

			payload, count, err = protocol.EncodeDeltaSnapshot(server.tick-1, remaining, flags, server.epoch, peer.quantized.delta.StreamID, page, own, records)

			if err != nil {
				return err
			}
			if server.metrics != nil {
				server.metrics.encode.observeSince(encodeStarted, server.metrics.active(encodeStarted))
				if server.metrics.active(encodeStarted) {
					if !split {
						server.metrics.quantizedOmitted += uint64(len(records) - count)
					}
					server.metrics.snapshotPayload.observe(float64(len(payload)))
				}
			}
			if deltaFrame != nil {
				deltaFrame.PageCount = page + 1
				for i, slotIndex := range recordSlots[:count] {
					wire := &server.wireSlots[slotIndex]
					deltaFrame.Entries[slotIndex] = snapshots.Entry{State: wire.cached, Generation: wire.definition.Generation, VisibilityTick: server.visibilityTick(peer, slotIndex), Page: page, Flags: 1}
					entry := &deltaFrame.Entries[slotIndex]
					entry.Flags, entry.Reason = deltaEntryMetrics(records[i], reasons[i])
					entry.Bytes = byte(len(records[i]))
				}
			}
			sendStarted := metricNow()
			server.metricStage("snapshot_send")
			if server.ended {
				if split || server.admission.mode != 0 {
					peer.quantized.finalPayloads = append(peer.quantized.finalPayloads, payload)
				} else {
					if err = peer.reliable.Queue(protocol.QuantizedSnapshot, payload); err != nil {
						peer.deliveryFailed = true
					}
				}
			} else {
				if server.delivery.Events {
					err = server.sendSnapshotWithEvents(peer, payload)
				} else {
					err = server.send(peer, protocol.QuantizedSnapshot, payload)
				}
				if err != nil {
					return err
				}
			}
			if server.metrics != nil {
				server.metrics.send.observeSince(sendStarted, server.metrics.active(sendStarted))
			}

			if !split {
				break
			}
			if count == len(records) {
				break
			}
			if count == 0 {
				return protocol.ErrQuantized
			}
			records, recordSlots = records[count:], recordSlots[count:]

			reasons = reasons[count:]

			page++
		}
	}
	if server.ended {
		server.finalSent = true
		if err := server.flushFinalSnapshots(ids, now); err != nil {
			return err
		}
	}
	return server.flushCombatEvents()
}

// 分割された最終状態は一度だけ固定し、Reliableに空きができた順に登録する。
// 最大128エンティティ分の完成済みページだけを保持し、tickごとに再生成しない。
func (server *Server) flushFinalSnapshots(ids []uint32, now time.Time) error {
	for _, id := range ids {
		peer := server.sessions[id]
		if peer.quantized == nil {
			continue
		}
		queued := false
		if payload := peer.quantized.finalModeStatus; payload != nil {
			if peer.reliable.PendingCount() >= protocol.MaxReliableBacklog {
				continue
			}
			if err := peer.reliable.Queue(protocol.MatchModeStatus, payload); err != nil {
				return err
			}
			peer.quantized.finalModeStatus = nil
			queued = true
		}
		for len(peer.quantized.finalPayloads) > 0 {
			if peer.reliable.PendingCount() >= protocol.MaxReliableBacklog {
				break
			}
			if err := peer.reliable.Queue(protocol.QuantizedSnapshot, peer.quantized.finalPayloads[0]); err != nil {
				return err
			}
			peer.quantized.finalPayloads[0] = nil
			peer.quantized.finalPayloads = peer.quantized.finalPayloads[1:]
			queued = true
		}
		if queued {
			if err := server.flush(peer, now); err != nil {
				return err
			}
		}
	}
	return nil
}
