#pragma once

#include "HKGameShared/World/Map/MapData.h"
#include <cstdint>
#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

/** @brief サーバーで保存した試合を、ライブ接続に依存せず再生するための時系列です。 */
struct MatchReplay
{
    // HKRPLY01 の固定長レコード。Windows クライアントの数値表現は little endian です。
    struct Player
    {
        std::uint32_t clientId, objectId;
        float x, y, z, yaw, pitch;
        std::uint16_t hp, ammo, kills, deaths;
        std::uint8_t life, flags, team, reserved;
        std::uint32_t damage, spawnEpoch;
    };
    struct Frame
    {
        std::uint32_t tick;
        std::vector<Player> players;
        Vector3 ringCenter{};
        float ringRadius = 0;
        std::vector<float> crouchPhases; //!< 再生用の進行度です。ファイル上のPlayerの形式には含めません。
    };
    struct Shot
    {
        std::uint32_t tick, shooter;
        std::array<float, 3> origin, endpoint;
    };
    MapData map;
    std::string matchId;
    std::map<std::uint32_t, std::string> names;
    std::vector<Frame> frames;
    std::vector<Shot> shots;

    /** @brief 選択した試合・地形・時系列を検証し、すべて正常な場合だけ出力を置換します。 */
    static bool Load(const std::filesystem::path& path, const std::string& expectedMatch, MatchReplay& output, std::string& error);
    /** @brief 指定秒の選手状態を補間します。切断・死亡・リスポーンをまたぐ補間を抑止します。 */
    std::vector<Player> Sample(float seconds) const;
    /** @brief 最終フレームの時刻を秒で返します。 */
    float Duration() const;
    /** @brief 指定時刻で確定済みの最新フレームの添字を返します。 */
    std::size_t FrameAt(float seconds) const;
};
