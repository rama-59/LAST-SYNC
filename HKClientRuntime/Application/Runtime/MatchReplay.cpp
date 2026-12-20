#include "MatchReplay.h"
#include "HKClientRuntime/Presentation/Player/Animation/PlayerAnimationResolver.h"
#include "10-Resource/JsonStoreSupport.h"
#include "HKGameShared/World/Map/MapDataSerializer.h"
#include "HKGameShared/World/Map/MapDownloadCache.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <fstream>
#include <set>
#include <string_view>

namespace
{
    constexpr float TICKS_PER_SECOND = 60.0f;
    static_assert(std::endian::native == std::endian::little && sizeof(MatchReplay::Player) == 48);
    static_assert(sizeof(MatchReplay::Shot) == 32);

    /** @brief v2の確定射線とリングを検査し、シーク可能な時刻順で保持します。 */
    bool ReadCombat(std::istream& input, MatchReplay& replay, MatchReplay::Frame& frame)
    {
        std::uint32_t count = 0;
        if (!input.read(reinterpret_cast<char*>(&count), sizeof(count)) || count > 8192) return false;
        for (std::uint32_t i = 0; i < count; ++i)
        {
            MatchReplay::Shot shot{};
            if (!input.read(reinterpret_cast<char*>(&shot), sizeof(shot)) || shot.tick > frame.tick
                || (!replay.shots.empty() && shot.tick < replay.shots.back().tick) || !replay.names.contains(shot.shooter))
                return false;
            for (int axis = 0; axis < 3; ++axis)
                if (!std::isfinite(shot.origin[axis]) || !std::isfinite(shot.endpoint[axis])) return false;
            replay.shots.push_back(shot);
        }
        std::uint32_t enabled;
        std::array<float, 4> ring{};
        if (!input.read(reinterpret_cast<char*>(&enabled), sizeof(enabled)) || enabled > 1 ||
            !input.read(reinterpret_cast<char*>(ring.data()), sizeof(ring))) return false;
        for (float v : ring) if (!std::isfinite(v)) return false;
        if (ring[3] < 0 || ring[3] > 6553.5f) return false;
        frame.ringCenter = {ring[0], ring[1], ring[2]};
        frame.ringRadius = enabled ? ring[3] : 0;
        return true;
    }

    /** @brief 長さを確認してから記録に埋め込まれた文字列を読み取ります。 */
    bool ReadText(std::istream& input, std::uint32_t size, std::string& text)
    {
        text.resize(size);
        return static_cast<bool>(input.read(text.data(), size));
    }

    /** @brief 本文と選択した試合を照合し、選手の表示名を読み取ります。 */
    bool ReadRoster(const std::string& json, MatchReplay& replay)
    {
        JsonStoreSupport::Value root;
        if (!JsonStoreSupport::Parse(json, root)) return false;
        const auto* match = JsonStoreSupport::String(root, "match_id");
        auto players = root.m_object.find("players");
        float rate = 0;
        if (!match || *match != replay.matchId || !JsonStoreSupport::Number(root, "ticks_per_second", rate)
            || rate != TICKS_PER_SECOND || players == root.m_object.end()
            || players->second.m_type != JsonStoreSupport::Value::TYPE::ARRAY
            || players->second.m_array.size() > 1024) return false;
        for (const auto& player : players->second.m_array)
        {
            auto id = player.m_object.find("client_id");
            const auto* name = JsonStoreSupport::String(player, "name");
            if (!name || name->size() > 256 || id == player.m_object.end()
                || id->second.m_type != JsonStoreSupport::Value::TYPE::NUMBER) return false;
            const double value = id->second.m_number;
            if (!(value >= 1 && value <= UINT32_MAX) || value != std::floor(value)
                || !replay.names.emplace(static_cast<std::uint32_t>(value), *name).second) return false;
        }
        return !replay.names.empty();
    }

    /** @brief 埋め込みマップを通常の配布マップと同じモデル参照制限で読み込みます。 */
    bool ReadMap(const std::string& bytes, MapData& map, std::string& error)
    {
        if (!MapDataSerializer::ParseDownloaded(bytes, map)) return false;
        std::set<std::string> models;
        for (const auto& object : map.m_objects)
            if (object.m_type == MAP_OBJECT_TYPE::MODEL) models.insert(object.m_modelPath);
        MapDownloadCache::Manifest manifest;
        manifest.name = map.m_name;
        manifest.sha256 = MapDownloadCache::Hash(bytes);
        manifest.size = static_cast<std::uint32_t>(bytes.size());
        manifest.fingerprint = CalculateMapFingerprint(map);
        manifest.models.assign(models.begin(), models.end());
        return MapDownloadCache::ValidateManifest(manifest, error);
    }
}

/** @brief サイズと識別子を確認し、欠落や余分なデータを含む試合を拒否します。 */
bool MatchReplay::Load(const std::filesystem::path& path, const std::string& expectedMatch, MatchReplay& output, std::string& error)
{
    error = "リプレイの形式または試合IDが一致しません。";
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size < 24 || size > 64u * 1024 * 1024) return false;
    std::ifstream input(path, std::ios::binary);
    std::array<char, 8> magic{};
    std::array<std::uint32_t, 4> header{};
    if (!input.read(magic.data(), magic.size()) || std::string_view(magic.data(), 8) != "HKRPLY01"
        || !input.read(reinterpret_cast<char*>(header.data()), sizeof(header))) return false;
    const auto [version, metaSize, mapSize, frameCount] = header;
    if ((version != 1 && version != 2) || metaSize > 256 * 1024 || mapSize > MapDownloadCache::MAX_BYTES
        || frameCount == 0 || frameCount > 250000 || 24ull + metaSize + mapSize + 8ull * frameCount > size) return false;
    MatchReplay replay;
    replay.matchId = expectedMatch;
    std::string metadata, mapBytes;
    if (!ReadText(input, metaSize, metadata) || !ReadRoster(metadata, replay)
        || !ReadText(input, mapSize, mapBytes) || !ReadMap(mapBytes, replay.map, error)) return false;
    error = "リプレイのフレームを読み取れません。";
    replay.frames.reserve(frameCount);
    for (std::uint32_t index = 0; index < frameCount; ++index)
    {
        std::array<std::uint32_t, 2> fields{};
        if (!input.read(reinterpret_cast<char*>(fields.data()), sizeof(fields))) return false;
        const auto [tick, count] = fields;
        if (count > replay.names.size() || (index == 0 ? tick != 0 : tick <= replay.frames.back().tick)) return false;
        Frame frame{tick, std::vector<Player>(count)};
        if (count && !input.read(reinterpret_cast<char*>(frame.players.data()), count * sizeof(Player))) return false;
        std::sort(frame.players.begin(), frame.players.end(), [](const Player& a, const Player& b) { return a.clientId < b.clientId; });
        std::uint32_t previous = 0;
        for (const auto& p : frame.players)
        {
            if (p.clientId == previous || !replay.names.contains(p.clientId) || !std::isfinite(p.x)
                || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(p.yaw) || !std::isfinite(p.pitch)) return false;
            previous = p.clientId;
        }
        // シークや一時停止でも同じ姿勢になるよう、前の記録から今回の時刻までの屈伸を積算します。
        const Frame* prior = replay.frames.empty() ? nullptr : &replay.frames.back();
        std::size_t prev = 0;
        frame.crouchPhases.reserve(count);
        for (const auto& player : frame.players)
        {
            // 以前の録画は予約値が0なので、従来どおりフラグから推定します。
            if (player.reserved > 0)
            {
                if (player.reserved > BattleProtocolContract::CrouchTicks + 1) return false;
                frame.crouchPhases.push_back((player.reserved - 1) / static_cast<float>(BattleProtocolContract::CrouchTicks));
                continue;
            }
            PlayerCrouchAnimation pose;
            if (prior)
            {
                while (prev < prior->players.size() && prior->players[prev].clientId < player.clientId) ++prev;
                if (prev < prior->players.size())
                {
                    const auto& old = prior->players[prev];
                    if (old.clientId == player.clientId && old.objectId == player.objectId &&
                        old.spawnEpoch == player.spawnEpoch && old.life == player.life && !((old.flags ^ player.flags) & 16))
                    {
                        pose.phase = prior->crouchPhases[prev];
                        pose.Advance((old.flags & 64) != 0, (tick - prior->tick) / TICKS_PER_SECOND);
                    }
                }
            }
            pose.Advance((player.flags & 64) != 0, 0);
            frame.crouchPhases.push_back(pose.phase);
        }
        if (version == 2 && !ReadCombat(input, replay, frame)) return false;
        replay.frames.push_back(std::move(frame));
    }
    if (input.peek() != std::char_traits<char>::eof()) return false;
    output = std::move(replay);
    error.clear();
    return true;
}

/** @brief 秒単位の再生時間を返します。 */
float MatchReplay::Duration() const
{
    return frames.empty() ? 0.0f : frames.back().tick / TICKS_PER_SECOND;
}

/** @brief シーク位置に隣接する2フレームから移動と照準だけを補間します。 */
std::vector<MatchReplay::Player> MatchReplay::Sample(float seconds) const
{
    if (frames.empty()) return {};
    const float tick = std::clamp(seconds, 0.0f, Duration()) * TICKS_PER_SECOND;
    const auto index = FrameAt(seconds);
    const auto& from = frames[index];
    const auto next = frames.begin() + index + 1;
    auto result = from.players;
    if (next == frames.end()) return result;
    const float alpha = (tick - from.tick) / (next->tick - from.tick);
    auto other = next->players.begin();
    for (auto& p : result)
    {
        while (other != next->players.end() && other->clientId < p.clientId) ++other;
        if (other == next->players.end() || other->clientId != p.clientId || other->objectId != p.objectId
            || p.spawnEpoch != other->spawnEpoch || p.life != other->life || ((p.flags ^ other->flags) & 16)) continue;
        p.x = std::lerp(p.x, other->x, alpha);
        p.y = std::lerp(p.y, other->y, alpha);
        p.z = std::lerp(p.z, other->z, alpha);
        p.yaw += std::remainder(other->yaw - p.yaw, 360.0f) * alpha;
        p.pitch = std::lerp(p.pitch, other->pitch, alpha);
    }
    return result;
}

/** @brief 初期・最終フレームも含め、記録時刻を二分探索します。 */
std::size_t MatchReplay::FrameAt(float seconds) const
{
    if (frames.empty() || !(seconds > 0)) return 0;
    if (seconds >= Duration()) return frames.size()-1;
    const auto next = std::upper_bound(frames.begin(), frames.end(), seconds * TICKS_PER_SECOND,
        [](float value, const Frame& frame) { return value < frame.tick; });
    return static_cast<std::size_t>(next - frames.begin() - 1);
}
