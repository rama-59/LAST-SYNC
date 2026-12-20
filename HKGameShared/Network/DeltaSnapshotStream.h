#pragma once

#include <array>
#include "12-Network/BattleProtocolContract.h"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "HKGameShared/World/WorldSnapshot.h"
#include "HKGameShared/Network/ScoreboardStream.h"
#include "HKGameShared/Network/ProjectileSerializer.h"
#include "12-Network/Serializer/ByteWriter.h"
#include "12-Network/Packet/PacketType.h"

// 固定長の整数はネットワークバイト順。符号付き座標はZigZag変換と可変長のLEB128で送る。
// 差分の基準は量子化した整数で保持し、補間済みの表示座標と分ける。
namespace DeltaSnapshotStream
{
    inline constexpr std::size_t SLOT_COUNT = BattleProtocolContract::MaxWireSlots;
    inline constexpr std::size_t HISTORY_COUNT = BattleProtocolContract::SnapshotHistoryLength;
    inline constexpr std::uint32_t BASELINE_MAX_AGE = BattleProtocolContract::SnapshotBaselineMaxAgeTicks;
    inline constexpr std::size_t MAX_PAGES = BattleProtocolContract::SnapshotMaxPages;
    inline constexpr std::size_t PAYLOAD_BUDGET = BattleProtocolContract::QuantizedPayloadBudget;
    inline constexpr std::uint8_t FORMAT = BattleProtocolContract::DeltaSnapshotFormat;
    // 可視定義の形式3は、形式2と同じ配置で送信時点の公開姿勢を保証する。
    inline constexpr std::uint8_t LEGACY_DEFINITION_FORMAT = BattleProtocolContract::VisibilityDefinitionFormat;
    inline constexpr std::uint8_t CURRENT_ANCHOR_FORMAT = BattleProtocolContract::CurrentAnchorFormat;
    inline constexpr double PUBLIC_STEP = BattleProtocolContract::PositionStepPublic;
    inline constexpr double OWN_STEP = BattleProtocolContract::PositionStepOwn;
    bool TickAfter(std::uint32_t a, std::uint32_t b);

    struct PublicState
    {
        std::array<std::int32_t, 3> position{};
        std::uint16_t yaw = 0, pitch = 0;
        bool alive = false, aiming = false, reloading = false;
        bool crouching = false, sprinting = false;
        std::uint8_t crouchStep = 0;
        bool operator==(const PublicState&) const = default;
    };
    // 旧形式だけが同じ可視期間の最新姿勢で補完可能。世代切替で無効にした姿勢は復活させない。
    enum class AnchorSource : std::uint8_t { None, Legacy, Current };
    // 通信上のスロットとプレイヤーの対応。世代と可視化開始Tickで同じスロットの再利用を区別する。
    struct Definition
    {
        std::uint32_t generation = 0, effectiveTick = 0, clientId = 0, objectId = 0;
        PublicState anchor;
        std::uint8_t slot = 0, yawBits = 8;
        bool active = false;
        AnchorSource anchorSource = AnchorSource::None;
    };
    struct Metadata
    {
        std::uint32_t tick = 0, generation = 0, clientId = 0, reloadTick = 0, deathTick = 0;
        std::uint16_t kills = 0, deaths = 0;
        std::uint8_t slot = 0, flags = 0;
    };
    /** @brief 接続とスロット世代に属する表示名です。 */
    struct PlayerIdentity
    {
        std::uint32_t generation = 0, clientId = 0, tick = 0;
        std::uint8_t slot = 0;
        std::string name;
    };
    // 全ページに付く自分専用の状態。公開状態より精密な座標と処理済み入力の通番を持つ。
    struct OwnState
    {
        std::array<std::int32_t, 3> position{};
        std::uint32_t generation = 0;
        std::uint16_t vertical = 0, hp = 0, ammo = 0, sequence = 0;
        std::uint8_t slot = 0;
        bool grounded = false;
        bool operator==(const OwnState&) const = default;
    };
    // スロット1件の絶対値または差分。差分のbaseAgeは基準Tickまでの距離、maskは更新する項目を表す。
    struct Record
    {
        PublicState state;
        std::uint32_t generation = 0, baseAge = 0;
        std::uint8_t slot = 0, mask = 0;
        bool absolute = false, teleport = false;
    };
    // 同一Tickを複数ページに分割できる。各ページに試合の共通情報・自分専用状態・他者の一部を含む。
    struct Page
    {
        std::uint64_t stream = 0;
        std::uint32_t tick = 0, remaining = 0;
        std::uint8_t flags = 0, epoch = 0, number = 0, yawBits = 8;
        OwnState own;
        std::vector<Record> records;
    };
    struct Event
    {
        PACKET_TYPE type = PACKET_TYPE::NONE;
        std::vector<std::uint8_t> payload;
    };
    bool ReadDefinitions(std::span<const std::uint8_t> bytes, std::vector<Definition>& out);
    /** @brief 現接続で最新姿勢付きの可視定義を要求します。 @param[out] writer 要求本文です。 @param[in] stream 接続固有のIDです。 */
    void WriteCurrentAnchorRequest(ByteWriter& writer, std::uint64_t stream);
    bool ReadMetadata(std::span<const std::uint8_t> bytes, std::vector<Metadata>& out);
    bool ReadPage(std::span<const std::uint8_t> bytes, Page& out);
    bool ReadEvents(std::span<const std::uint8_t> bytes, std::uint32_t& tick, std::vector<Event>& out);
    bool SplitEvents(std::span<const std::uint8_t> bytes, Page& page, std::vector<Event>& events);

    // 接続ごとに定義・差分復元用の履歴・表示用の最新値を保持する。
    // 可視範囲の変化やパケットの順序逆転で、履歴と表示が互いに上書きされないようにする。
    class Receiver
    {
    public:
        void Reset(std::uint64_t stream = 0, std::uint32_t clientId = 0);
        bool Definitions(std::span<const std::uint8_t> bytes);
        bool MetadataPacket(std::span<const std::uint8_t> bytes);
        /** @brief 現接続の表示名一覧を検証して保持します。 @param[in] bytes Reliable本文です。 @return 全件が有効ならtrueです。 */
        bool IdentitiesPacket(std::span<const std::uint8_t> bytes);
        /** @brief 可視定義と一致する表示名を取得します。 @param[in] playerId ClientIDです。 @return 未受信・退場済みなら空です。 */
        std::string_view GetPlayerDisplayName(ClientId playerId) const;
        bool Snapshot(std::span<const std::uint8_t> bytes);
        bool Snapshot(const Page& page);
        bool Trace(std::span<const std::uint8_t> bytes, ShotTraceMessage& out) const;
        // 更新があった場合だけ、表示用Snapshotと現在の戦績を作成する。
        bool TakeSnapshot(WorldSnapshot& out, std::vector<PlayerScore>& scores);
        // 受理したページのTickと番号を、次に送る入力へ追加する。
        void AppendAck(ByteWriter& writer);
        std::uint64_t Stream() const { return stream; }
        /** @brief 表示名を含む初期定義の再取得が必要か確認します。 @return 不足時はtrueです。 */
        bool NeedsDefinitions() const;
        void DefinitionRequestSent() { needsDefinitions = false; }
    private:
        struct Entry
        {
            PublicState state;
            std::uint32_t generation = 0, visibility = 0;
            std::uint8_t page = 0, yawBits = 8;
            bool valid = false;
            bool operator==(const Entry&) const = default;
        };
        // receivedは受理ページ、reportedは送信入力へ一度でも受領確認を載せたページのビット集合。
        struct Frame
        {
            std::array<Entry, SLOT_COUNT> entries{};
            OwnState own;
            std::uint32_t tick = 0, remaining = 0;
            std::uint8_t flags = 0, epoch = 0, received = 0, reported = 0;
            bool valid = false;
        };
        const Frame* Find(std::uint32_t tick) const;
        std::array<Definition, SLOT_COUNT> definitions{};
        std::array<Metadata, SLOT_COUNT> metadata{};
        std::array<PlayerIdentity, SLOT_COUNT> identities{};
        bool hasIdentities = false;
        std::array<Entry, SLOT_COUNT> displayed{};
        std::array<std::uint32_t, SLOT_COUNT> displayTicks{};
        std::array<Frame, HISTORY_COUNT> history{};
        OwnState own;
        std::uint64_t stream = 0;
        std::uint32_t clientId = 0, tick = 0, remaining = 0, commandSequence = 0;
        std::uint8_t epoch = 0, flags = 0;
        std::size_t ackCursor = 0;
        bool known = false, dirty = false, needsDefinitions = false;
    };
}
