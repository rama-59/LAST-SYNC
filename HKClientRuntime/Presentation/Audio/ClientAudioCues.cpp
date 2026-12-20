#include "ClientAudioCues.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace
{
    constexpr std::array<const char*, static_cast<std::size_t>(GAME_SOUND::COUNT)> SOUND_FILE_NAMES{
        "fire.wav",
        "impact_wall.wav",
        "impact_player.wav",
        "hit_confirm.wav",
        "kill_confirm.wav",
        "hurt.wav",
        "death.wav",
        "reload.wav",
        "empty.wav",
        "jump.wav",
        "land.wav",
        "footstep_a.wav",
        "footstep_b.wav",
        "match_start.wav",
        "match_end.wav",
        "countdown.wav",
        "ui_hover.wav",
        "ui_click.wav",
        "ui_back.wav",
    };

    // 残りミリ秒を表示と同じ切り上げ秒へ変換する関数
    std::uint32_t CeilSeconds(std::uint32_t _milliseconds)
    {
        return (_milliseconds + 999U) / 1000U;
    }
}

const char* GetGameSoundFileName(GAME_SOUND _sound)
{
    const std::size_t index = static_cast<std::size_t>(_sound);
    if (index < SOUND_FILE_NAMES.size())
    {
        return SOUND_FILE_NAMES[index];
    }
    return nullptr;
}

// 同期した自分の状態変化から効果音を選ぶ関数
// 前回と今回の両方にプレイヤーがいる場合に、死亡への遷移と生存中のリロード開始を検出して音を追加します。
void CollectLocalPlayerCues(
    const LocalPlayerAudioSample& _previous,
    const LocalPlayerAudioSample& _current,
    std::vector<GAME_SOUND>& _cues)
{
    // 初回受信やプレイヤー切替では過去との差分が意味を持たないため鳴らしません。
    if (!_previous.m_hasPlayer || !_current.m_hasPlayer)
    {
        return;
    }
    // 前回から死亡へ変化した瞬間と、生存中にリロードを開始した瞬間だけ音を追加し、同じ状態で連続再生しません。
    if (_previous.m_lifeState == PLAYER_LIFE_STATE::ALIVE
        && _current.m_lifeState == PLAYER_LIFE_STATE::DEAD)
    {
        _cues.push_back(GAME_SOUND::DEATH);
    }
    if (!_previous.m_isReloading && _current.m_isReloading
        && _current.m_lifeState == PLAYER_LIFE_STATE::ALIVE)
    {
        _cues.push_back(GAME_SOUND::RELOAD);
    }
}

// 同期した試合状態の変化から効果音を選ぶ関数
// 試合終了・開始を検出し、進行中は残り10〜1秒の表示秒数が減った瞬間だけカウント音を追加します。
void CollectMatchCues(
    const MatchAudioSample& _previous,
    const MatchAudioSample& _current,
    std::vector<GAME_SOUND>& _cues)
{
    // 終了通知を優先し、開始・終了が同時に変わった場合に両方の音を鳴らさないようにします。
    if (!_previous.m_isEnded && _current.m_isEnded)
    {
        _cues.push_back(GAME_SOUND::MATCH_END);
        return;
    }
    if (!_previous.m_isStarted && _current.m_isStarted && !_current.m_isEnded)
    {
        _cues.push_back(GAME_SOUND::MATCH_START);
        return;
    }
    if (!_previous.m_isStarted || !_current.m_isStarted || _current.m_isEnded || _current.m_isPaused)
    {
        return;
    }

    // 表示の秒数が減った瞬間だけ鳴らし、同じ秒の間に何度も鳴らさないようにします。
    const std::uint32_t previousSeconds = CeilSeconds(_previous.m_remainingMilliseconds);
    const std::uint32_t currentSeconds = CeilSeconds(_current.m_remainingMilliseconds);
    if (currentSeconds < previousSeconds
        && currentSeconds >= 1
        && currentSeconds <= MATCH_COUNTDOWN_SECONDS)
    {
        _cues.push_back(GAME_SOUND::COUNTDOWN);
    }
}

bool AdvanceFootstep(
    FootstepState& _state,
    float _horizontalDistance,
    bool _isGrounded,
    GAME_SOUND& _sound)
{
    if (!_isGrounded || !std::isfinite(_horizontalDistance) || _horizontalDistance <= 0.0f)
    {
        if (!_isGrounded)
        {
            // 着地音と足音が重ならないよう、着地後は半歩進んでから鳴らします。
            _state.m_distanceSinceStep = FOOTSTEP_STRIDE_METERS * 0.5f;
        }
        return false;
    }

    _state.m_distanceSinceStep += (std::min)(_horizontalDistance, FOOTSTEP_STRIDE_METERS);
    if (_state.m_distanceSinceStep < FOOTSTEP_STRIDE_METERS)
    {
        return false;
    }
    _state.m_distanceSinceStep -= FOOTSTEP_STRIDE_METERS;
    if (_state.m_isNextLeft)
    {
        _sound = GAME_SOUND::FOOTSTEP_A;
    }
    else
    {
        _sound = GAME_SOUND::FOOTSTEP_B;
    }
    _state.m_isNextLeft = !_state.m_isNextLeft;
    return true;
}
