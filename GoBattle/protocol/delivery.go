// 配信方式に関する通信データの定義を担当するファイル。

package protocol

// フェーズ2の調整値。距離はm、時間は60Hzのtick。
const DeliveryPhaseCount = 3

// MaxBatchDatagrams は一度のバッチ送信でまとめるデータグラムの上限数。
const MaxBatchDatagrams = 128

// SnapshotEventsFormat は SnapshotEvents 本文の形式番号。
const SnapshotEventsFormat = 1

// SnapshotEventsHeaderSize は SnapshotEvents 本文の固定ヘッダー長（byte）。
const SnapshotEventsHeaderSize = 3

// IdentifiedMetadataFormat は ClientID 付きプレイヤーメタデータの形式番号。
const IdentifiedMetadataFormat = 2

// AOIMaxOthers は一人のクライアントへ同時に送る他プレイヤー数の上限（関心領域の枠数）。
const AOIMaxOthers = 32
const AOIMinResidenceTicks = 30   // 定義ACKより先に入替え続けることを防ぎ、通知の頻発を抑える。
const AOIAgePriorityPerTick = 0.1 // 距離1m分の優先度を未送信10tickで蓄積する。

// フェーズ3の履歴・確認・再同期条件。ACKはReliable/Inputの連番とは独立させる。
const SnapshotFullIntervalTicks = 60

// SnapshotMaxAgeMilliseconds はスナップショットを有効と見なす最大経過時間（ms）。
const SnapshotMaxAgeMilliseconds = 1000

// SnapshotAckEntriesPerCommand は一つの入力コマンドに載せられるスナップショット受領確認の件数上限。
const SnapshotAckEntriesPerCommand = 3

// DeltaSnapshotEventsFormat は差分スナップショット本文の形式番号。
const DeltaSnapshotEventsFormat = 2

// DeltaSnapshotHeaderSize は差分スナップショット本文の固定ヘッダー長（byte）。
const DeltaSnapshotHeaderSize = 23

// SnapshotAckExtensionFormat は入力コマンドに付ける受領確認拡張の形式番号。
const SnapshotAckExtensionFormat = 1

// SnapshotAckExtensionHeaderSize は受領確認拡張の固定ヘッダー長（byte）。
const SnapshotAckExtensionHeaderSize = 10

// SnapshotHandshakeExtensionFormat は Handshake に付けるスナップショット拡張の形式番号。
const SnapshotHandshakeExtensionFormat = 1

// SnapshotHandshakeExtensionSize は Handshake のスナップショット拡張の長さ（byte）。
const SnapshotHandshakeExtensionSize = 9

// DeltaPositionMask は差分レコードの Mask で「位置が更新された」ことを示すビット。
const DeltaPositionMask = 1

// DeltaPoseMask は差分レコードの Mask で「姿勢・状態フラグが更新された」ことを示すビット。
const DeltaPoseMask = 2
