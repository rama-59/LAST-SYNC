#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "01-Core/ClientId.h"
#include "HKGameShared/World/PlayerState.h"
#include "HKClientRuntime/Network/Connection/ClientConnection.h"

/**
 * @brief プレイ用HUDが表示する排他的な画面状態です。
 */
enum class HUD_STATE
{
    DISCONNECTED,
    CONNECTING,
    WAITING_FOR_MATCH,
    ALIVE,
    DEAD,
    MATCH_ENDED,
    SPECTATING,
};

/**
 * @brief スコアボードへ表示する1プレイヤー分の値です。
 */
struct HudScoreboardEntry
{
    ClientId m_clientIdValue = INVALID_CLIENT_ID;
    std::uint16_t m_killCount = 0;
    std::uint16_t m_deathCount = 0;
    bool m_isLocalPlayer = false;
    bool m_isMatchWinner = false;
};

/**
 * @brief 接続状態とサーバー確定の試合状態からHUD状態を決定します。
 * @details 未接続・接続中・試合待機・終了を順に判定し、試合中はプレイヤーの生存状態で表示を分けます。
 * @param[in] _connectionState 現在の接続状態です。
 * @param[in] _isMatchStarted 試合開始済みの場合はtrueです。
 * @param[in] _isMatchEnded 試合終了済みの場合はtrueです。
 * @param[in] _hasLocalPlayer ローカルPlayerのSnapshotを受信済みの場合はtrueです。
 * @param[in] _lifeState サーバー確定のローカルPlayer生存状態です。
 * @return 表示すべきHUD状態です。
 */
HUD_STATE ResolveHudState(
    CLIENT_CONNECTION_STATE _connectionState,
    bool _isMatchStarted,
    bool _isMatchEnded,
    bool _hasLocalPlayer,
    PLAYER_LIFE_STATE _lifeState);

/**
 * @brief ミリ秒を切り上げ秒のmm:ss表記へ変換します。
 * @details ミリ秒を秒へ切り上げ、分と秒に分けてmm:ss形式に整えます。
 * @param[in] _milliseconds 表示対象の残りミリ秒です。
 * @return mm:ss形式のASCII文字列です。
 */
std::string FormatHudClock(std::uint32_t _milliseconds);

/**
 * @brief Snapshot受信値から経過時間を差し引いた表示用残り時間を求めます。
 * @details 最後に受信した残り時間から受信後の経過時間を引き、0未満にならないよう制限します。
 * @param[in] _receivedMilliseconds Snapshotで受信した残りミリ秒です。
 * @param[in] _elapsedMilliseconds Snapshot受信後の経過ミリ秒です。
 * @return 0を下限とする表示用残りミリ秒です。
 */
std::uint32_t InterpolateHudRemainingMilliseconds(
    std::uint32_t _receivedMilliseconds,
    std::uint64_t _elapsedMilliseconds);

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
    bool _isMatchEnded);

/**
 * @brief スコアボードをKill降順、Death昇順、ClientId昇順へ整列します。
 * @details キル数の降順、デス数の昇順、ClientIdの昇順で並べ、同成績でも順序を一定にします。
 * @param[in,out] _entries 整列対象の表示用コピーです。
 */
void SortHudScoreboardEntries(std::vector<HudScoreboardEntry>& _entries);
