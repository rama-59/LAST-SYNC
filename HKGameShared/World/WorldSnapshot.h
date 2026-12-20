#pragma once

#include <cstdint>
#include <vector>

#include "06-World/TransformSnapshot.h"
#include "PlayerStateSnapshot.h"

/**
 * @brief 特定Tick時点のGameWorld全体の状態を保存する構造体です。
 */
struct WorldSnapshot
{
    std::uint32_t m_tick = 0; //!< Snapshotを取得した固定更新Tickです。
    std::uint32_t m_matchRemainingMilliseconds = 0; //!< 開始後は試合残り時間。未開始は0=通常待機、1..10000=開始予告です。
    bool m_isMatchStarted = false; //!< サーバー操作で試合が開始済みの場合はtrueです。
    bool m_isMatchEnded = false; //!< 試合時間が終了している場合はtrueです。
    bool m_isMatchPaused = false; //!< サーバー操作で試合進行を一時停止中の場合はtrueです。
    std::uint8_t m_matchInputEpoch = 0; //!< 古い試合状態の入力を拒否するための入力世代です。
    std::vector<TransformSnapshot> m_transforms; //!< 各GameObjectのTransform状態一覧です。
    std::vector<PlayerStateSnapshot> m_players; //!< プレイヤーの位置、対戦状態、予測補正状態です。
};

