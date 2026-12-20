// 接続先ごとのスナップショット配信タイミングを担当するファイル。

package server

import (
	"fmt"
	"hkframework/battle/protocol"
)

// deliveryPhaseCount はスナップショット配信を分散させる位相の数。
const deliveryPhaseCount = protocol.DeliveryPhaseCount

// DeliveryOptions は版28専用。既定値ではフェーズ1の配信順を維持する。
type DeliveryOptions struct {
	Stagger                  bool // スロット番号で配信Tickをずらし、送信を位相ごとに分散する。
	Events                   bool // 送信待ちの弾道イベントをスナップショットのデータグラムに同梱する。
	Batch                    bool // 複数データグラムをまとめて送る（Linux では sendmmsg）。
	AOI                      bool // 関心領域（距離と優先度）で送る他プレイヤーを絞る。
	Delta                    bool // 受領確認に基づく差分スナップショットを使う。
	Split                    bool // 完全状態のエンティティを独立したデータグラムに分けて送る。
	BattleRoyaleFullInterest bool
}

// SetDeliveryOptions は接続開始前に配信方式を確定する。位相分散と同梱は3 Tick周期を前提とする。
func (server *Server) SetDeliveryOptions(options DeliveryOptions) error {
	if server.connection != nil {
		return fmt.Errorf("select delivery options before Run")
	}
	if options.Stagger {
		if server.settings.SnapshotIntervalTicks != deliveryPhaseCount {
			return fmt.Errorf("stagger requires snapshot interval 3")
		}
	}
	if options.Events {
		if server.settings.SnapshotIntervalTicks != deliveryPhaseCount {
			return fmt.Errorf("event bundling requires snapshot interval 3")
		}
	}
	// 現行プロトコルの配信は AOI と差分を前提とし、呼び出し側の指定では無効化しない。
	options.AOI, options.Delta = true, true
	server.delivery = options
	return nil
}

// peerPhaseDue はスロットごとに送信 Tick を分散する。終了後は最終状態の配信を待たせない。
func (server *Server) peerPhaseDue(peer *session) bool {
	if !server.delivery.Stagger {
		return true
	}
	if server.ended {
		return true
	}
	slot, exists := server.slotByClient[peer.id]
	if !exists {
		return false // スロット未割り当てのため配信対象にならない。
	}
	return server.tick%deliveryPhaseCount == uint32(slot)%deliveryPhaseCount
}
