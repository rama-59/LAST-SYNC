#include "HudState.h"

#include <algorithm>
#include <format>

/**
 * @brief 接続状態とサーバー確定の試合状態からHUD状態を決定します。
 * @details 未接続・接続中・試合待機・終了を順に判定し、試合中はプレイヤーの生存状態で表示を分けます。
 */
HUD_STATE ResolveHudState(
    CLIENT_CONNECTION_STATE _connectionState,
    bool _isMatchStarted,
    bool _isMatchEnded,
    bool _hasLocalPlayer,
    PLAYER_LIFE_STATE _lifeState)
{
    if (_connectionState == CLIENT_CONNECTION_STATE::DISCONNECTED)
    {
        return HUD_STATE::DISCONNECTED;
    }
    if (_connectionState == CLIENT_CONNECTION_STATE::CONNECTING)
    {
        return HUD_STATE::CONNECTING;
    }
    if (!_isMatchStarted || !_hasLocalPlayer)
    {
        return HUD_STATE::WAITING_FOR_MATCH;
    }
    if (_isMatchEnded)
    {
        return HUD_STATE::MATCH_ENDED;
    }
    if (_lifeState == PLAYER_LIFE_STATE::DEAD)
    {
        return HUD_STATE::DEAD;
    }
    return HUD_STATE::ALIVE;
}

/**
 * @brief ミリ秒を切り上げ秒のmm:ss表記へ変換します。
 * @details ミリ秒を秒へ切り上げ、分と秒に分けてmm:ss形式に整えます。
 */
std::string FormatHudClock(std::uint32_t _milliseconds)
{
    const std::uint32_t seconds = (_milliseconds + 999U) / 1000U;
    return std::format("{:02}:{:02}", seconds / 60U, seconds % 60U);
}

/**
 * @brief Snapshot受信値から経過時間を差し引いた表示用残り時間を求めます。
 * @details 最後に受信した残り時間から受信後の経過時間を引き、0未満にならないよう制限します。
 */
std::uint32_t InterpolateHudRemainingMilliseconds(
    std::uint32_t _receivedMilliseconds,
    std::uint64_t _elapsedMilliseconds)
{
    if (_elapsedMilliseconds >= _receivedMilliseconds)
    {
        return 0;
    }
    return _receivedMilliseconds - static_cast<std::uint32_t>(_elapsedMilliseconds);
}

/**
 * @brief 試合状態に応じたHUD表示用の残り時間を求めます。
 * @details 試合進行中だけ受信後の経過時間を差し引き、未開始・停止・終了時は受信値を維持します。
 * @param[in] _receivedMilliseconds Snapshotで受信した残りミリ秒です。
 * @param[in] _elapsedMilliseconds Snapshot受信後の経過ミリ秒です。
 * @param[in] _isMatchStarted 試合開始済みの場合はtrueです。
 * @param[in] _isMatchPaused 試合一時停止中の場合はtrueです。
 * @param[in] _isMatchEnded 試合終了済みの場合はtrueです。
 * @return 進行中は補間値、それ以外はサーバー受信値です。
 */
std::uint32_t ResolveHudClockRemainingMilliseconds(
    std::uint32_t _receivedMilliseconds,
    std::uint64_t _elapsedMilliseconds,
    bool _isMatchStarted,
    bool _isMatchPaused,
    bool _isMatchEnded)
{
    if (!_isMatchStarted || _isMatchPaused || _isMatchEnded)
    {
        return _receivedMilliseconds;
    }
    return InterpolateHudRemainingMilliseconds(_receivedMilliseconds, _elapsedMilliseconds);
}

/**
 * @brief スコアボードを表示優先順へ整列します。
 * @details キル数の降順、デス数の昇順、ClientIdの昇順で並べ、同成績でも順序を一定にします。
 */
void SortHudScoreboardEntries(std::vector<HudScoreboardEntry>& _entries)
{
    std::sort(
        _entries.begin(),
        _entries.end(),
        [](const HudScoreboardEntry& _left, const HudScoreboardEntry& _right)
        {
            if (_left.m_killCount != _right.m_killCount)
            {
                return _left.m_killCount > _right.m_killCount;
            }
            if (_left.m_deathCount != _right.m_deathCount)
            {
                return _left.m_deathCount < _right.m_deathCount;
            }
            return _left.m_clientIdValue < _right.m_clientIdValue;
        });
}
