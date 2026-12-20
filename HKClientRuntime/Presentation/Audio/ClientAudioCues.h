#pragma once

#include <cstdint>
#include <vector>

#include "HKGameShared/World/PlayerState.h"

/**
 * @brief クライアントが鳴らす効果音の種類です。
 * @note ファイル名は GetGameSoundFileName で解決し、Data/Sounds/ から読み込みます。
 */
enum class GAME_SOUND : std::uint8_t
{
    FIRE,
    IMPACT_WALL,
    IMPACT_PLAYER,
    HIT_CONFIRM,
    KILL_CONFIRM,
    HURT,
    DEATH,
    RELOAD,
    EMPTY,
    JUMP,
    LAND,
    FOOTSTEP_A,
    FOOTSTEP_B,
    MATCH_START,
    MATCH_END,
    COUNTDOWN,
    UI_HOVER,
    UI_CLICK,
    UI_BACK,
    COUNT,
};

/**
 * @brief 効果音のWAVファイル名を取得します。
 * @param[in] _sound 対象の効果音です。
 * @return 拡張子付きのファイル名です。範囲外はnullptrです。
 */
const char* GetGameSoundFileName(GAME_SOUND _sound);

/**
 * @brief ローカルプレイヤーの音の契機を判定するための状態です。
 */
struct LocalPlayerAudioSample
{
    bool m_hasPlayer = false; //!< ローカルPlayerの状態を受信済みの場合はtrueです。
    PLAYER_LIFE_STATE m_lifeState = PLAYER_LIFE_STATE::ALIVE; //!< 生存状態です。
    bool m_isReloading = false; //!< リロード中の場合はtrueです。
};

/**
 * @brief 試合進行の音の契機を判定するための状態です。
 */
struct MatchAudioSample
{
    bool m_isStarted = false; //!< 試合開始済みの場合はtrueです。
    bool m_isEnded = false; //!< 試合終了済みの場合はtrueです。
    bool m_isPaused = false; //!< 一時停止中の場合はtrueです。
    std::uint32_t m_remainingMilliseconds = 0; //!< 表示用の残り時間です。
};

/** @brief 残り時間のカウントダウン音を鳴らし始める秒数です。 */
inline constexpr std::uint32_t MATCH_COUNTDOWN_SECONDS = 10;

/** @brief 足音1歩あたりの水平移動距離です。移動速度5m/sで約3歩/秒になります。 */
inline constexpr float FOOTSTEP_STRIDE_METERS = 1.7f;

/**
 * @brief ローカルプレイヤーの状態変化から鳴らす音を集めます。
 * @details 前回と今回の両方にプレイヤーがいる場合に、死亡への遷移と生存中のリロード開始を検出して音を追加します。
 * @param[in] _previous 前回の状態です。
 * @param[in] _current 今回の状態です。
 * @param[out] _cues 鳴らす音を追加する配列です。
 * @note 状態の立ち上がりで判定するため、Snapshotの間引きや再送に強くなります。
 */
void CollectLocalPlayerCues(
    const LocalPlayerAudioSample& _previous,
    const LocalPlayerAudioSample& _current,
    std::vector<GAME_SOUND>& _cues);

/**
 * @brief 試合状態の変化から鳴らす音を集めます。
 * @details 試合終了・開始を検出し、進行中は残り10〜1秒の表示秒数が減った瞬間だけカウント音を追加します。
 * @param[in] _previous 前回の状態です。
 * @param[in] _current 今回の状態です。
 * @param[out] _cues 鳴らす音を追加する配列です。
 */
void CollectMatchCues(
    const MatchAudioSample& _previous,
    const MatchAudioSample& _current,
    std::vector<GAME_SOUND>& _cues);

/**
 * @brief 足音の歩幅を管理する状態です。
 */
struct FootstepState
{
    float m_distanceSinceStep = 0.0f; //!< 前の足音からの水平移動距離です。
    bool m_isNextLeft = true; //!< 次に鳴らす足音が左足の場合はtrueです。
};

/**
 * @brief 水平移動量を積算し、1歩分に達したら足音を返します。
 * @param[in,out] _state プレイヤーごとの足音状態です。
 * @param[in] _horizontalDistance 今回の水平移動距離です。
 * @param[in] _isGrounded 接地している場合はtrueです。空中では積算をやめます。
 * @param[out] _sound 鳴らす足音です。
 * @return 足音を鳴らす場合はtrueです。
 * @note 瞬間移動(補正・復活)で大量に鳴らないよう、1回で進める距離を1歩分に制限します。
 */
bool AdvanceFootstep(
    FootstepState& _state,
    float _horizontalDistance,
    bool _isGrounded,
    GAME_SOUND& _sound);
