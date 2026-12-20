#include "DeltaSnapshotStream.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include "12-Network/UserName.h"
#include "HKGameShared/Network/CombatEventSerializer.h"

namespace DeltaSnapshotStream
{
namespace
{
    // 量子化形式専用の読み取り。途中で欠けた場合は失敗を保持し、末尾まで消費できたときだけ結果を採用する。
    class Reader
    {
    public:
        explicit Reader(std::span<const std::uint8_t> value) : bytes(value) {}
        std::uint8_t U8() { if (offset == bytes.size()) { valid = false; return 0; } return bytes[offset++]; }
        std::uint16_t U16() { const auto a = U8(); return (std::uint16_t(a) << 8) | U8(); }
        std::uint32_t U32() { const auto a = U16(); return (std::uint32_t(a) << 16) | U16(); }
        std::uint64_t U64() { const auto a = U32(); return (std::uint64_t(a) << 32) | U32(); }
        // LEB128の各バイトから7ビットずつ復元し、余分な桁を持つ表現と指定ビット数を超える値を拒否する。
        std::uint64_t Var(unsigned bits = 32)
        {
            std::uint64_t result = 0;
            for (unsigned shift = 0; shift < bits; shift += 7)
            {
                const auto byte = U8();
                result |= std::uint64_t(byte & 127) << shift;
                if (!(byte & 128))
                {
                    if ((shift != 0 && (byte & 127) == 0) || result >= (std::uint64_t(1) << bits)) valid = false;
                    return result;
                }
            }
            valid = false;
            return 0;
        }
        // ZigZagの下位1ビットから符号を戻す。負の座標や位置差も短い可変長形式で送れる。
        std::int32_t Signed()
        {
            const auto value = static_cast<std::uint32_t>(Var());
            return std::bit_cast<std::int32_t>((value >> 1) ^ (0U - (value & 1)));
        }
        std::span<const std::uint8_t> Bytes(std::size_t count)
        {
            if (count > bytes.size() - offset) { valid = false; return {}; }
            const auto result = bytes.subspan(offset, count); offset += count; return result;
        }
        bool Done() const { return valid && offset == bytes.size(); }
        bool valid = true;
    private:
        std::span<const std::uint8_t> bytes;
        std::size_t offset = 0;
    };
    // 上位4ビットがYawのビット幅、下位4ビットがPitchのビット幅。受信できる組み合わせを先に確認する。
    bool Bits(std::uint8_t value) { return (value >> 4) >= 8 && (value >> 4) <= 10 && (value & 15) == 7; }
    // 試合の終了・一時停止は開始済みの場合だけ有効で、同時には成立しない。
    bool Flags(std::uint8_t value) { return !(value & ~7) && (!(value & 6) || (value & 1)) && (value & 6) != 6; }
    // 3バイトに詰めた照準と状態を展開する。テレポートは差分に使えないため、呼び出し元へ別に返す。
    PublicState Pose(Reader& r, std::uint8_t yawBits, bool& teleport)
    {
        const auto a = r.U8(); const auto b = r.U8(); const auto c = r.U8();
        const std::uint32_t packed = (std::uint32_t(a) << 16) | (std::uint32_t(b) << 8) | c;
        if ((packed & ~(7U << 21)) >> (yawBits + 11)) r.valid = false;
        PublicState result;
        result.crouching = (packed & (1U << 21)) != 0;
        result.sprinting = (packed & (1U << 22)) != 0;
        if (result.crouching && result.sprinting) r.valid = false;
        // 屈伸途中だけ追加の1バイトを読み、端点は従来の姿勢ビットから復元します。
        if (packed & (1U << 23))
        {
            result.crouchStep = r.U8();
            if (!result.crouchStep || result.crouchStep >= BattleProtocolContract::CrouchTicks) r.valid = false;
        }
        else if (result.crouching) result.crouchStep = BattleProtocolContract::CrouchTicks;
        result.yaw = static_cast<std::uint16_t>((packed >> 11) & 1023);
        result.pitch = (packed >> 4) & 127;
        result.alive = (packed & 1) != 0; result.aiming = (packed & 2) != 0; result.reloading = (packed & 4) != 0;
        teleport = (packed & 8) != 0;
        return result;
    }
    // 自分の予測補正に使う精密座標・接地・鉛直速度と、HP・弾数・処理済み入力番号を復元する。
    bool ReadOwn(Reader& r, OwnState& own)
    {
        const auto first = r.U8(); own.slot = first & 127; own.grounded = (first & 128) != 0;
        own.generation = static_cast<std::uint32_t>(r.Var());
        for (auto& coordinate : own.position) coordinate = r.Signed();
        const auto packed = r.U32();
        own.vertical = static_cast<std::uint16_t>(packed >> 12);
        own.hp = (packed >> 5) & 127; own.ammo = packed & 31; own.sequence = r.U16();
        return r.Done() && own.generation != 0 && !(packed >> 25) && own.hp <= BattleProtocolContract::MaxHP && own.ammo <= BattleProtocolContract::MaxAmmo;
    }
    struct TraceData
    {
        std::array<std::int32_t, 3> origin{}, end{};
        std::uint32_t generation = 0, id = 0, tick = 0;
        std::uint8_t slot = 0, kind = 0;
    };
    bool ReadTrace(std::span<const std::uint8_t> bytes, TraceData& trace)
    {
        Reader r(bytes);
        const auto first = r.U8(); trace.slot = first & 127;
        trace.generation = static_cast<std::uint32_t>(r.Var()); trace.id = r.U32();
        const auto key = r.Var(33); trace.tick = static_cast<std::uint32_t>(key >> 1);
        trace.kind = (first >> 7) | ((key & 1) << 1);
        if (trace.generation == 0 || trace.id == 0 || trace.kind > 2) return false;
        // 終点は発射点からの差分。整数で復元し、座標のオーバーフローと最大射程を超える線分を拒否する。
        for (auto& coordinate : trace.origin) coordinate = r.Signed();
        std::int64_t squared = 0;
        for (std::size_t axis = 0; axis < 3; ++axis)
        {
            const std::int64_t delta = r.Signed();
            const std::int64_t value = std::int64_t(trace.origin[axis]) + delta;
            if (delta < -30003 || delta > 30003 || value < INT32_MIN || value > INT32_MAX) return false;
            trace.end[axis] = static_cast<std::int32_t>(value); squared += delta * delta;
        }
        return r.Done() && squared <= std::int64_t(30003) * 30003;
    }
    Vector3 Position(const std::array<std::int32_t, 3>& value, double step)
    {
        return {static_cast<float>(value[0] * step), static_cast<float>(value[1] * step), static_cast<float>(value[2] * step)};
    }
    std::uint32_t Remaining(std::uint32_t now, std::uint32_t start, std::uint32_t duration)
    {
        if (TickAfter(start, now)) return duration * 1000 / 60;
        const auto elapsed = now - start;
        return elapsed >= duration ? 0 : (duration - elapsed) * 1000 / 60;
    }
}

// 32ビットTickの周回をまたいでも、差が半周未満の範囲で前後関係を比較できる。
bool TickAfter(std::uint32_t a, std::uint32_t b) { return std::bit_cast<std::int32_t>(a - b) > 0; }

// 旧サーバーはこの要求を無視する。形式3の定義が実際に届くまでは早期表示しない。
void WriteCurrentAnchorRequest(ByteWriter& writer, std::uint64_t stream)
{
    writer.WriteUInt8(CURRENT_ANCHOR_FORMAT);
    writer.WriteUInt32(static_cast<std::uint32_t>(stream >> 32));
    writer.WriteUInt32(static_cast<std::uint32_t>(stream));
}

// スロットを現在のプレイヤーと結び付ける定義。有効な定義にだけIDと初期姿勢が付く。
bool ReadDefinitions(std::span<const std::uint8_t> bytes, std::vector<Definition>& out)
{
    if (bytes.size() > PAYLOAD_BUDGET) return false;
    Reader r(bytes); const auto format = r.U8(); const auto count = r.U8(); const auto bits = r.U8();
    if ((format != LEGACY_DEFINITION_FORMAT && format != CURRENT_ANCHOR_FORMAT) || count == 0 || count > SLOT_COUNT || !Bits(bits)) return false;
    std::array<bool, SLOT_COUNT> seen{}; std::vector<Definition> result;
    for (unsigned i = 0; i < count; ++i)
    {
        Definition d; const auto first = r.U8(); d.slot = first & 127; d.active = (first & 128) != 0; d.yawBits = bits >> 4;
        d.generation = static_cast<std::uint32_t>(r.Var()); d.effectiveTick = r.U32();
        if (!d.generation || seen[d.slot]) return false; seen[d.slot] = true;
        if (d.active)
        {
            d.anchorSource = format == CURRENT_ANCHOR_FORMAT ? AnchorSource::Current : AnchorSource::Legacy;
            d.clientId = r.U32(); d.objectId = r.U32(); bool teleport = false;
            d.anchor = Pose(r, d.yawBits, teleport);
            for (auto& coordinate : d.anchor.position) coordinate = r.Signed();
            if (d.clientId < 2 || d.objectId == 0 || teleport) return false;
        }
        result.push_back(d);
    }
    if (!r.Done()) return false; out = std::move(result); return true;
}

// 座標の配信とは別に、戦績とリロード・死亡の開始Tickを受け取る。
bool ReadMetadata(std::span<const std::uint8_t> bytes, std::vector<Metadata>& out)
{
    if (bytes.size() > PAYLOAD_BUDGET) return false;
    Reader r(bytes); const auto format = r.U8(); const auto count = r.U8(); const auto tick = r.U32();
    if (format != FORMAT || count == 0 || count > SLOT_COUNT) return false;
    std::array<bool, SLOT_COUNT> seen{}; std::vector<Metadata> result;
    for (unsigned i = 0; i < count; ++i)
    {
        Metadata m; m.tick = tick; m.slot = r.U8(); m.generation = static_cast<std::uint32_t>(r.Var()); m.clientId = r.U32();
        m.kills = r.U16(); m.deaths = r.U16(); m.flags = r.U8(); m.reloadTick = r.U32(); m.deathTick = r.U32();
        if (m.slot >= SLOT_COUNT || seen[m.slot] || !m.generation || m.clientId < 2 || (m.flags & ~7)) return false;
        seen[m.slot] = true; result.push_back(m);
    }
    if (!r.Done()) return false; out = std::move(result); return true;
}

bool ReadPage(std::span<const std::uint8_t> bytes, Page& out)
{
    if (bytes.size() > PAYLOAD_BUDGET) return false;
    Reader r(bytes); Page page;
    const auto format = r.U8(); const auto bits = r.U8(); page.yawBits = bits >> 4;
    page.tick = r.U32(); page.remaining = r.U32(); page.flags = r.U8(); page.epoch = r.U8();
    const auto ownSize = r.U8(); const auto count = r.U8(); page.stream = r.U64(); page.number = r.U8();
    if (format != FORMAT || !Bits(bits) || !Flags(page.flags) || count > SLOT_COUNT || !page.stream || page.number >= MAX_PAGES) return false;
    // 自分用の本文を分けて読み、後続レコードのバイトを自分用データとして消費しない。
    Reader ownReader(r.Bytes(ownSize)); if (!ReadOwn(ownReader, page.own)) return false;
    std::array<bool, SLOT_COUNT> seen{};
    for (unsigned i = 0; i < count; ++i)
    {
        Record record; const auto first = r.U8(); record.slot = first & 127; record.absolute = (first & 128) != 0;
        record.generation = static_cast<std::uint32_t>(r.Var());
        if (!record.absolute) record.baseAge = static_cast<std::uint32_t>(r.Var());
        record.mask = r.U8();
        if (!record.generation || seen[record.slot] || (record.mask & ~3) || (record.absolute && record.mask != 3)
            || (!record.absolute && (record.baseAge == 0 || record.baseAge > BASELINE_MAX_AGE))) return false;
        seen[record.slot] = true;
        // マスクに応じて姿勢と位置を読む。差分の位置はここでは加算せず、基準ページの照合後に復元する。
        if (record.mask & 2) record.state = Pose(r, page.yawBits, record.teleport);
        if (!record.absolute && record.teleport) return false;
        if (record.mask & 1) for (auto& coordinate : record.state.position) coordinate = r.Signed();
        page.records.push_back(record);
    }
    if (!r.Done()) return false; out = std::move(page); return true;
}

// 束内の種別と本文を先に全件検証し、壊れた通知が混じる場合は戦闘イベントを部分的に公開しない。
bool ReadEvents(std::span<const std::uint8_t> bytes, std::uint32_t& tick, std::vector<Event>& out)
{
    if (bytes.size() > 1195) return false;
    Reader r(bytes); const auto format = r.U8(); const auto count = r.U8(); const auto eventTick = r.U32();
    if (format != 1 || count == 0) return false;
    std::vector<Event> result;
    for (unsigned i = 0; i < count; ++i)
    {
        Event event; event.type = static_cast<PACKET_TYPE>(r.U8()); const auto size = r.U16(); const auto payload = r.Bytes(size);
        bool valid = false;
        if (event.type == PACKET_TYPE::QUANTIZED_SHOT_TRACE) { TraceData trace; valid = ReadTrace(payload, trace); }
        if (event.type == PACKET_TYPE::DAMAGE_APPLIED) { DamageAppliedMessage damage; valid = CombatEventSerializer::Read(payload, damage); }
        if (!valid) return false;
        event.payload.assign(payload.begin(), payload.end()); result.push_back(std::move(event));
    }
    if (!r.Done()) return false; tick = eventTick; out = std::move(result); return true;
}

bool SplitEvents(std::span<const std::uint8_t> bytes, Page& page, std::vector<Event>& events)
{
    if (bytes.size() > 1195) return false;
    Reader r(bytes); if (r.U8() != FORMAT) return false;
    const auto size = r.U16(); Page decoded;
    if (!ReadPage(r.Bytes(size), decoded)) return false;
    if (!r.valid || bytes.size() < 3U + size) return false;
    // 同梱されたページとイベント束の配信Tickを照合してから、両方を呼び出し元へ渡す。
    std::uint32_t tick = 0; std::vector<Event> result;
    if (!ReadEvents(bytes.subspan(3 + size), tick, result) || tick != decoded.tick) return false;
    page = std::move(decoded); events = std::move(result); return true;
}

// 接続の終端・開始時に識別子と履歴を初期化し、前回の接続で受け取った状態を次の接続へ持ち越さない。
void Receiver::Reset(std::uint64_t newStream, std::uint32_t newClient)
{
    definitions = {}; metadata = {}; identities = {}; hasIdentities = false; displayed = {}; displayTicks = {}; history = {}; own = {};
    stream = newStream; clientId = newClient; tick = remaining = commandSequence = 0; epoch = flags = 0;
    ackCursor = 0; known = dirty = needsDefinitions = false;
}

// 新しい可視期間の定義だけを採用し、再送で初回姿勢や退場済みの対象を復活させない。
bool Receiver::Definitions(std::span<const std::uint8_t> bytes)
{
    std::vector<Definition> incoming; if (!ReadDefinitions(bytes, incoming)) return false;
    needsDefinitions = false;
    for (const auto& d : incoming)
    {
        const auto& previous = definitions[d.slot];
        if (d.generation < previous.generation || (previous.generation != 0 && TickAfter(previous.effectiveTick, d.effectiveTick))) continue;
        if (d.active && d.generation == previous.generation && d.effectiveTick == previous.effectiveTick)
        {
            // 接続直後に旧形式が先着した場合だけ、同じ相手の最新姿勢で補う。
            if (!previous.active || previous.anchorSource != AnchorSource::Legacy || d.anchorSource != AnchorSource::Current
                || previous.clientId != d.clientId || previous.objectId != d.objectId || displayed[d.slot].valid) continue;
        }
        // スロットの再割り当てや可視化開始Tickの変更時に、以前の姿勢を次の表示へ流用しない。
        if (d.generation != previous.generation || d.effectiveTick != previous.effectiveTick || !d.active)
            displayed[d.slot] = {};
        // 可視範囲（AOI）から一時的に外れても戦績は保持する。退場を示す新しい世代で戦績を消す。
        if (!d.active && d.generation > metadata[d.slot].generation) metadata[d.slot] = {};
        if (d.generation > identities[d.slot].generation) identities[d.slot] = {};
        definitions[d.slot] = d; dirty = true;
    }
    return true;
}

bool Receiver::MetadataPacket(std::span<const std::uint8_t> bytes)
{
    std::vector<Metadata> incoming; if (!ReadMetadata(bytes, incoming)) return false;
    for (const auto& m : incoming)
    {
        const auto& previous = metadata[m.slot];
        if (m.generation < previous.generation || (previous.generation && TickAfter(previous.tick, m.tick))) continue;
        metadata[m.slot] = m; dirty = true;
    }
    return true;
}

// 全件を一時領域へ復元し、接続・名前・重複を検証してから反映する関数
bool Receiver::IdentitiesPacket(std::span<const std::uint8_t> bytes)
{
    if (bytes.size() > PAYLOAD_BUDGET) return false;
    Reader reader(bytes);
    const auto format = reader.U8();
    const auto count = reader.U8();
    const auto incomingStream = reader.U64();
    const auto incomingTick = reader.U32();
    if (format != 1 || count == 0 || count > SLOT_COUNT || !stream || incomingStream != stream) return false;
    std::array<bool, SLOT_COUNT> seen{};
    std::vector<PlayerIdentity> incoming;
    for (unsigned index = 0; index < count; ++index)
    {
        PlayerIdentity identity;
        identity.slot = reader.U8();
        identity.generation = static_cast<std::uint32_t>(reader.Var());
        identity.clientId = reader.U32();
        identity.tick = incomingTick;
        const auto size = reader.U8();
        const auto name = reader.Bytes(size);
        if (!reader.valid || identity.slot >= SLOT_COUNT || seen[identity.slot] || !identity.generation
            || identity.clientId < 2 || size == 0 || size > UserNamePolicy::MAX_ASSIGNED_BYTES) return false;
        identity.name.assign(reinterpret_cast<const char*>(name.data()), name.size());
        if (!UserNamePolicy::ValidateAssignedName(identity.name)) return false;
        const auto& definition = definitions[identity.slot];
        const auto& previous = identities[identity.slot];
        if ((definition.active && definition.generation == identity.generation && definition.clientId != identity.clientId)
            || (previous.generation == identity.generation && previous.clientId != identity.clientId)) return false;
        seen[identity.slot] = true;
        incoming.push_back(std::move(identity));
    }
    if (!reader.Done()) return false;
    hasIdentities = true;
    for (auto& identity : incoming)
    {
        auto& previous = identities[identity.slot];
        if (identity.generation < definitions[identity.slot].generation || identity.generation < previous.generation
            || (identity.generation == previous.generation && TickAfter(previous.tick, identity.tick))) continue;
        previous = std::move(identity);
    }
    return true;
}

// 可視スロットの世代とClientIDを照合し、以前の参加者の名前を表示させない関数
std::string_view Receiver::GetPlayerDisplayName(ClientId playerId) const
{
    for (std::size_t slot = 0; slot < SLOT_COUNT; ++slot)
    {
        const auto& definition = definitions[slot];
        const auto& identity = identities[slot];
        if (definition.active && definition.clientId == playerId && identity.clientId == playerId
            && identity.generation == definition.generation) return identity.name;
    }
    return {};
}

// HandshakeAckより先に消費されたReliableの名前も、既存の再取得経路で回復する関数
bool Receiver::NeedsDefinitions() const
{
    if (needsDefinitions) return true;
    if (!hasIdentities) return false;
    for (std::size_t slot = 0; slot < SLOT_COUNT; ++slot)
    {
        const auto& definition = definitions[slot];
        const auto& identity = identities[slot];
        if (definition.active && (definition.generation != identity.generation
            || definition.clientId != identity.clientId || identity.name.empty())) return true;
    }
    return false;
}

const Receiver::Frame* Receiver::Find(std::uint32_t value) const
{
    for (const auto& frame : history) if (frame.valid && frame.tick == value) return &frame;
    return nullptr;
}

bool Receiver::Snapshot(std::span<const std::uint8_t> bytes)
{
    Page page; return ReadPage(bytes, page) && Snapshot(page);
}

bool Receiver::Snapshot(const Page& page)
{
    // ストリームIDと入力世代で受信履歴を分ける。Tick差がちょうど半周の場合は順序を決められない。
    if (page.stream != stream || !stream) return false;
    if (known && page.tick - tick == 0x80000000U) return false;
    if (known && page.epoch != epoch && !TickAfter(page.tick, tick)) return false;
    const auto& ownDefinition = definitions[page.own.slot];
    if (!ownDefinition.active || ownDefinition.generation != page.own.generation || ownDefinition.clientId != clientId
        || TickAfter(ownDefinition.effectiveTick, page.tick))
    {
        if (ownDefinition.generation < page.own.generation) needsDefinitions = true;
        return false;
    }
    // ページの全件を一時領域に復元する。1件でも差分を復元できないページを受領済みにはしない。
    std::array<Entry, SLOT_COUNT> staged{};
    for (const auto& record : page.records)
    {
        const auto& d = definitions[record.slot];
        if (!d.active || d.generation != record.generation || TickAfter(d.effectiveTick, page.tick))
        {
            if (d.generation < record.generation) needsDefinitions = true;
            return false;
        }
        PublicState state = record.state;
        if (!record.absolute)
        {
            if (!known || page.epoch != epoch) return false;
            const auto* baseFrame = Find(page.tick - record.baseAge);
            if (!baseFrame) return false;
            // 同じスロット番号でも再入場前の基準は使えない。世代・可視化開始Tick・量子化の精度を照合する。
            const auto& base = baseFrame->entries[record.slot];
            if (!base.valid || base.generation != record.generation || base.visibility != d.effectiveTick || base.yawBits != page.yawBits) return false;
            state = base.state;
            if (record.mask & 2) { state = record.state; state.position = base.state.position; }
            if (record.mask & 1) for (std::size_t axis = 0; axis < 3; ++axis)
            {
                const auto value = std::int64_t(base.state.position[axis]) + record.state.position[axis];
                if (value < INT32_MIN || value > INT32_MAX) return false;
                state.position[axis] = static_cast<std::int32_t>(value);
            }
        }
        staged[record.slot] = {state, record.generation, d.effectiveTick, page.number, page.yawBits, true};
    }
    // 同一Tickの固定情報が一致し、同じプレイヤーを別ページが更新していないことを反映前に確認する。
    // 同じページの再受信は、記録済みの内容と一致する場合だけ受理する。
    const Frame* existing = (known && page.epoch == epoch) ? Find(page.tick) : nullptr;
    if (existing)
    {
        if (existing->own != page.own || existing->remaining != page.remaining || existing->flags != page.flags) return false;
        if (existing->received & (1 << page.number))
        {
            for (std::size_t slot = 0; slot < SLOT_COUNT; ++slot)
            {
                const auto& previous = existing->entries[slot];
                if (previous.valid && previous.page == page.number) { if (previous != staged[slot]) return false; }
                else if (staged[slot].valid) return false;
            }
            return true;
        }
        for (const auto& record : page.records) if (existing->entries[record.slot].valid) return false;
    }
    // 差分の基準として有用なページを残し、満杯時は最古のフレームから入れ替える。
    std::size_t index = HISTORY_COUNT;
    if (existing) index = static_cast<std::size_t>(existing - history.data());
    else if (known && page.epoch == epoch)
    {
        for (std::size_t i = 0; i < HISTORY_COUNT; ++i) if (!history[i].valid) { index = i; break; }
        if (index == HISTORY_COUNT)
        {
            index = 0;
            for (std::size_t i = 1; i < HISTORY_COUNT; ++i) if (TickAfter(history[index].tick, history[i].tick)) index = i;
            if (!TickAfter(page.tick, history[index].tick)) return false;
        }
    }
    else
    {
        // 試合の世代が進んでも旧試合の初回姿勢へ戻さない。新しいTickの先着定義は残す。
        if (known)
            for (auto& d : definitions)
                if (!TickAfter(d.effectiveTick, tick)) d.anchorSource = AnchorSource::None;
        history = {}; displayed = {}; index = 0;
    }
    auto& frame = history[index];
    if (!existing)
    {
        frame = {}; frame.valid = true; frame.tick = page.tick; frame.epoch = page.epoch;
        frame.own = page.own; frame.remaining = page.remaining; frame.flags = page.flags;
    }
    for (const auto& record : page.records)
    {
        frame.entries[record.slot] = staged[record.slot];
        // 後着ページは差分の基準には使うが、個々のプレイヤーの表示を古いTickへ戻さない。
        if (!displayed[record.slot].valid || TickAfter(page.tick, displayTicks[record.slot]))
        {
            displayed[record.slot] = staged[record.slot]; displayTicks[record.slot] = page.tick; dirty = true;
        }
    }
    frame.received |= 1 << page.number;
    if (!known || TickAfter(page.tick, tick))
    {
        // 通信上は16ビットの入力確認番号を、周回を考慮してクライアント予測の32ビット通番へ伸ばす。
        const auto advance = std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(page.own.sequence - static_cast<std::uint16_t>(commandSequence)));
        if (advance > 0) commandSequence += static_cast<std::uint32_t>(advance);
        own = page.own; tick = page.tick; epoch = page.epoch; flags = page.flags; remaining = page.remaining;
        known = dirty = true;
    }
    return true;
}

// 整数で保持した受信状態から表示用のコピーを作る。座標を浮動小数へ戻すのはこの段階。
bool Receiver::TakeSnapshot(WorldSnapshot& out, std::vector<PlayerScore>& scores)
{
    if (!known || !dirty) return false;
    WorldSnapshot result; result.m_tick = tick; result.m_matchRemainingMilliseconds = remaining;
    result.m_isMatchStarted = (flags & 1) != 0; result.m_isMatchEnded = (flags & 2) != 0;
    result.m_isMatchPaused = (flags & 4) != 0; result.m_matchInputEpoch = epoch;
    for (std::size_t slot = 0; slot < SLOT_COUNT; ++slot)
    {
        const auto& d = definitions[slot]; const auto& display = displayed[slot];
        const bool local = slot == own.slot && d.generation == own.generation && d.clientId == clientId;
        // 他者の最新姿勢は表示専用。実際のページが届くまで履歴にも受領確認にも追加しない。
        if (!d.active || TickAfter(d.effectiveTick, tick)) continue;
        if (!display.valid && !local && (d.anchorSource != AnchorSource::Current || d.clientId == clientId)) continue;
        const auto& state = display.valid ? display.state : d.anchor;
        PlayerStateSnapshot player; player.m_clientIdValue = d.clientId; player.m_objectIdValue = d.objectId;
        player.m_position = Position(state.position, PUBLIC_STEP);
        player.m_aimYawDegrees = state.yaw * (360.0f / (1 << (display.valid ? display.yawBits : d.yawBits)));
        player.m_aimPitchDegrees = state.pitch * (180.0f / 127) - 90;
        player.m_lifeState = state.alive ? PLAYER_LIFE_STATE::ALIVE : PLAYER_LIFE_STATE::DEAD;
        player.m_isAiming = state.aiming; player.m_isReloading = state.reloading;
        player.m_crouchStep = state.crouchStep;
        player.m_isCrouching = state.crouching; player.m_isSprinting = state.sprinting;
        const auto& m = metadata[slot];
        if (m.generation == d.generation && m.clientId == d.clientId)
        {
            player.m_killCount = m.kills; player.m_deathCount = m.deaths; player.m_isMatchWinner = (m.flags & 1) != 0;

        }
        // 自分は公開座標より精密な座標と処理済み入力を使い、予測の再計算に渡す。
        if (local)
        {
            player.m_position = Position(own.position, OWN_STEP); player.m_hp = own.hp; player.m_currentAmmo = own.ammo;
            player.m_lifeState = own.hp ? PLAYER_LIFE_STATE::ALIVE : PLAYER_LIFE_STATE::DEAD;
            player.m_verticalVelocity = float(own.vertical * ((BattleProtocolContract::VerticalMax - BattleProtocolContract::VerticalMin) / ((1 << BattleProtocolContract::VerticalBits) - 1)) + BattleProtocolContract::VerticalMin);
            player.m_isGrounded = own.grounded; player.m_lastProcessedCommandSequence = commandSequence;
        }
        if (m.generation == d.generation && m.clientId == d.clientId)
        {
            player.m_reloadRemainingMilliseconds = player.m_isReloading ? Remaining(tick, m.reloadTick, AmmoTuning::RELOAD_DURATION_TICKS) : 0;
            player.m_respawnRemainingMilliseconds = player.m_lifeState == PLAYER_LIFE_STATE::DEAD ? Remaining(tick, m.deathTick, BattleProtocolContract::RespawnTicks) : 0;
        }
        result.m_players.push_back(player);
    }
    // 戦績は可視範囲と独立しているので、画面に出ていないプレイヤーも保持済みの戦績に含める。
    std::vector<PlayerScore> allScores;
    for (const auto& m : metadata) if (m.generation) allScores.push_back({m.clientId, m.kills, m.deaths, (m.flags & 1) != 0});
    out = std::move(result); scores = std::move(allScores); dirty = false; return true;
}

void Receiver::AppendAck(ByteWriter& writer)
{
    constexpr std::size_t capacity = HISTORY_COUNT * MAX_PAGES;
    std::vector<std::size_t> selected;
    const auto eligible = [&](std::size_t index)
    {
        const auto& f = history[index / MAX_PAGES];
        return f.valid && tick - f.tick <= BASELINE_MAX_AGE && (f.received & (1 << (index % MAX_PAGES)));
    };
    // 未報告の最古ページを優先し、残りの枠で既報告のページも巡回する。前の入力パケットでACKが失われても再報告できる。
    std::size_t oldest = capacity;
    for (std::size_t i = 0; i < capacity; ++i)
    {
        if (!eligible(i) || (history[i / MAX_PAGES].reported & (1 << (i % MAX_PAGES)))) continue;
        if (oldest == capacity || TickAfter(history[oldest / MAX_PAGES].tick, history[i / MAX_PAGES].tick)) oldest = i;
    }
    if (oldest != capacity) selected.push_back(oldest);
    for (std::size_t scanned = 0; scanned < capacity && selected.size() < 3; ++scanned)
    {
        const auto i = ackCursor; ackCursor = (ackCursor + 1) % capacity;
        if (i != oldest && eligible(i)) selected.push_back(i);
    }
    writer.WriteUInt8(1); writer.WriteUInt32(static_cast<std::uint32_t>(stream >> 32)); writer.WriteUInt32(static_cast<std::uint32_t>(stream));
    writer.WriteUInt8(static_cast<std::uint8_t>(selected.size()));
    for (auto i : selected)
    {
        auto& frame = history[i / MAX_PAGES]; const auto page = static_cast<std::uint8_t>(i % MAX_PAGES);
        writer.WriteUInt32(frame.tick); writer.WriteUInt8(page); frame.reported |= 1 << page;
    }
}

bool Receiver::Trace(std::span<const std::uint8_t> bytes, ShotTraceMessage& out) const
{
    TraceData trace; if (!ReadTrace(bytes, trace)) return false;
    // 現在の可視定義を経由して射手を確定し、入退場前の通知を別の射手に結び付けない。
    const auto& d = definitions[trace.slot];
    if (!d.active || d.generation != trace.generation || TickAfter(d.effectiveTick, trace.tick)) return false;
    ShotTraceMessage result; result.m_shooterClientId = d.clientId; result.m_shotId = trace.id; result.m_fireTick = trace.tick;
    result.m_origin = Position(trace.origin, PUBLIC_STEP); result.m_endpoint = Position(trace.end, PUBLIC_STEP);
    result.m_kind = static_cast<SHOT_HIT_KIND>(trace.kind);
    out = result; return true;
}
}
