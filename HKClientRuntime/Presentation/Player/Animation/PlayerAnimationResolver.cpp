#include "PlayerAnimationResolver.h"

#include "HKGameShared/World/Simulation.h"
#include <algorithm>
#include <array>
#include <cmath>

void PlayerAnimationResolver::EstimateRemoteMotion(
    RemotePlayerMotionEstimate& _estimate,
    float _verticalDistance,
    float _movementDistance,
    float _deltaSeconds,
    bool _hasPreviousPosition,
    bool _isGroundProbeAvailable,
    bool _isGroundDetected)
{
    constexpr float VELOCITY_SMOOTHING_SECONDS = 0.10f;
    constexpr float RISING_SPEED_THRESHOLD = 1.0f; // 床の吸着範囲内でも離陸を検出する速度[m/s]です。
    constexpr float POSITION_JUMP_DISTANCE = 0.5f; // 大きな位置補正を移動速度に含めない距離[m]です。

    // マップ未読込時は接地を判断できないため、未初期化として待機姿勢を使います。
    if (!_isGroundProbeAvailable)
    {
        _estimate = {};
        return;
    }

    // 初回や大きな位置補正は速度として扱わず、受信位置を新しい基準にします。
    bool isVelocitySampleValid = _hasPreviousPosition;
    if (!std::isfinite(_deltaSeconds))
    {
        // 経過時間が有限でなければ速度を計算できません。
        isVelocitySampleValid = false;
    }
    else if (_deltaSeconds <= 0.0f)
    {
        // 経過時間が0以下では移動距離を速度へ変換できません。
        isVelocitySampleValid = false;
    }
    if (!std::isfinite(_verticalDistance))
    {
        // 不正な高さの差が速度とアニメーションに伝播するのを防ぎます。
        isVelocitySampleValid = false;
    }
    if (!std::isfinite(_movementDistance))
    {
        // 移動距離が不正な場合は位置補正の大きさを判定できません。
        isVelocitySampleValid = false;
    }
    else if (_movementDistance >= POSITION_JUMP_DISTANCE)
    {
        // ワープや大きな補正を通常の上昇・下降として扱いません。
        isVelocitySampleValid = false;
    }
    if (!isVelocitySampleValid)
    {
        _estimate.verticalVelocity = 0.0f;
    }
    else
    {
        const float measuredVelocity = _verticalDistance / _deltaSeconds;
        const float smoothingRatio = (std::min)(_deltaSeconds / VELOCITY_SMOOTHING_SECONDS, 1.0f);
        _estimate.verticalVelocity += (measuredVelocity - _estimate.verticalVelocity) * smoothingRatio;
    }

    // 接地吸着は足元から一定距離まで検出するため、明確な上昇中は空中として扱います。
    _estimate.isGrounded = _isGroundDetected;
    if (_estimate.verticalVelocity > RISING_SPEED_THRESHOLD)
    {
        // 床の吸着範囲に残っていても、上昇中は離陸したものとして扱います。
        _estimate.isGrounded = false;
    }
    _estimate.isInitialized = true;
}

// 同期済み状態と表示速度から再生クリップを選ぶ関数
// 未初期化・死亡・空中・着地・リロードを優先し、それ以外は照準状態と移動方向・速度に応じた動作を返します。
PlayerAnimOutput PlayerAnimationResolver::Resolve(const PlayerAnimInput& _input)
{
    // 初回の接地確認が完了するまでは表示位置と速度が未確定のため、必ず待機姿勢にします。
    if (!_input.m_isMotionInitialized)
    {
        return { "Idle", true };
    }
    // 死亡・空中・着地・リロードを移動クリップより先に選び、走行状態でこれらの動作を上書きしません。
    if (_input.m_lifeState == PLAYER_LIFE_STATE::DEAD)
    {
        return { "Death", false };
    }
    if (!_input.m_isGrounded)
    {
        if (_input.m_jumpPhase == PLAYER_JUMP_ANIMATION_PHASE::JUMP)
        {
            return { "Jump", false };
        }
        if (_input.m_jumpPhase == PLAYER_JUMP_ANIMATION_PHASE::FALL)
        {
            return { "Fall", true };
        }
        if (_input.m_verticalVelocity > 0.0f)
        {
            return { "Jump", false };
        }
        return { "Fall", true };
    }
    if (_input.m_jumpPhase == PLAYER_JUMP_ANIMATION_PHASE::LAND)
    {
        return { "Land", false };
    }
    if (_input.m_isReloading)
    {
        return { "Reload", true };
    }

    // 補間後の速度と前回クリップから移動中か判断し、境界付近の小さな速度変化で待機と移動が頻繁に切り替わるのを抑えます。
    const bool hasDirectionInput = _input.m_forwardSpeed != 0.0f || _input.m_strafeSpeed != 0.0f;
    const bool isMoving = IsMovingWithHysteresis(_input.m_horizontalSpeed, _input.m_previousClip);
    if (_input.m_isCrouching)
    {
        if (isMoving)
        {
            return { _input.m_isAiming ? "AimCrouchWalk" : "CrouchWalk", true };
        }
        return { _input.m_isAiming ? "AimCrouchIdle" : "CrouchIdle", true };
    }
    // 照準中はADS用の待機・移動へ分け、方向がある場合は前後左右と走行速度に合わせたクリップを選びます。
    if (_input.m_isAiming)
    {
        if (!isMoving)
        {
            return { "AimIdle", true };
        }
        // 方向情報を持たない既存呼び出しは、従来どおりAimWalkを返します。
        if (!hasDirectionInput)
        {
            return { "AimWalk", true };
        }
        const LOCOMOTION_DIRECTION direction = ResolveLocomotionDirection(
            _input.m_forwardSpeed, _input.m_strafeSpeed, _input.m_previousClip);
        if (direction == LOCOMOTION_DIRECTION::FORWARD)
        {
            if (IsRunningWithHysteresis(_input.m_forwardSpeed, _input.m_previousClip))
            {
                return { "AimRun", true };
            }
            return { "AimWalk", true };
        }
        if (direction == LOCOMOTION_DIRECTION::BACKWARD)
        {
            return { "AimWalkBack", true };
        }
        if (direction == LOCOMOTION_DIRECTION::LEFT)
        {
            return { "AimWalkLeft", true };
        }
        return { "AimWalkRight", true };
    }
    if (!isMoving)
    {
        return { "Idle", true };
    }
    // 方向情報を持たない既存呼び出しは、従来どおり水平速度だけでRunを選びます。
    if (!hasDirectionInput)
    {
        return { "Run", true };
    }
    const LOCOMOTION_DIRECTION direction = ResolveLocomotionDirection(
        _input.m_forwardSpeed, _input.m_strafeSpeed, _input.m_previousClip);
    if (direction == LOCOMOTION_DIRECTION::FORWARD)
    {
        if (IsRunningWithHysteresis(_input.m_forwardSpeed, _input.m_previousClip))
        {
            return { "Run", true };
        }
        return { "Walk", true };
    }
    if (direction == LOCOMOTION_DIRECTION::BACKWARD)
    {
        return { "WalkBack", true };
    }
    if (direction == LOCOMOTION_DIRECTION::LEFT)
    {
        return { "WalkLeft", true };
    }
    return { "WalkRight", true };
}

// ダッシュの歩調と離陸後の短い踏み切りに必要な再生設定を求める関数
PlayerAnimPlayback PlayerAnimationResolver::ResolvePlayback(
    std::string_view _requestedClip, std::string_view _resolvedClip, double _durationSeconds,
    bool _isSprinting)
{
    PlayerAnimPlayback playback;
    if (_isSprinting && _requestedClip == _resolvedClip
        && (_resolvedClip == "Run" || _resolvedClip == "Walk" || _resolvedClip == "WalkBack"
            || _resolvedClip == "WalkLeft" || _resolvedClip == "WalkRight"))
    {
        playback.m_clipSpeed = static_cast<float>(BattleProtocolContract::SprintSpeed) / Simulation::PLAYER_MOVE_SPEED;
        return playback;
    }
    if (_requestedClip != "Jump" || _resolvedClip != "Jump"
        || !std::isfinite(_durationSeconds) || _durationSeconds <= 0.0)
    {
        return playback;
    }
    playback.m_startTimeSeconds = _durationSeconds * JUMP_START_TIME_RATIO;
    // 標準素材の残り0.267秒を0.18秒へ短縮し、短い代替素材は減速させない。
    playback.m_clipSpeed = static_cast<float>(std::clamp(
        (_durationSeconds - playback.m_startTimeSeconds) / JUMP_TRANSITION_SECONDS, 1.0, 4.0));
    playback.m_blendSeconds = 0.04f;
    return playback;
}

// 接地状態、短い踏み切り時間、実クリップ完了通知から共有ジャンプ段階を更新する関数
// 接地の変化・上昇速度・経過時間・再生完了を使ってJump・Fall・Landを切り替え、段階ごとの時間を管理します。
void PlayerAnimationResolver::AdvanceJumpAnimation(
    PlayerJumpAnimationState& _state,
    float _deltaSeconds,
    bool _isMotionInitialized,
    bool _isAlive,
    bool _isGrounded,
    float _verticalVelocity,
    bool _isPhaseClipFinished,
    bool _isLandingAvailable)
{
    if (!_isMotionInitialized || !_isAlive)
    {
        _state = {};
        return;
    }

    float validDeltaSeconds = 0.0f;
    if (std::isfinite(_deltaSeconds) && _deltaSeconds > 0.0f)
    {
        validDeltaSeconds = _deltaSeconds;
    }
    const bool isRising = std::isfinite(_verticalVelocity) && _verticalVelocity > 0.0f;
    const auto setPhase = [&_state](PLAYER_JUMP_ANIMATION_PHASE _phase)
    {
        if (_state.m_phase != _phase)
        {
            _state.m_phase = _phase;
            _state.m_phaseElapsedSeconds = 0.0f;
        }
    };

    // 最初に得た接地状態を基準に現在の段階を決め、受信直後を新しい着地として扱わないようにします。
    if (!_state.m_hasGroundState)
    {
        _state.m_hasGroundState = true;
        _state.m_wasGrounded = _isGrounded;
        if (_isGrounded)
        {
            setPhase(PLAYER_JUMP_ANIMATION_PHASE::NONE);
        }
        else if (isRising)
        {
            setPhase(PLAYER_JUMP_ANIMATION_PHASE::JUMP);
        }
        else
        {
            setPhase(PLAYER_JUMP_ANIMATION_PHASE::FALL);
        }
        return;
    }

    // 接地へ変わった瞬間に着地段階へ入り、着地クリップの完了後に通常の地上動作へ戻します。
    _state.m_phaseElapsedSeconds += validDeltaSeconds;
    if (_isGrounded)
    {
        if (!_state.m_wasGrounded)
        {
            if (_isLandingAvailable)
            {
                setPhase(PLAYER_JUMP_ANIMATION_PHASE::LAND);
            }
            else
            {
                setPhase(PLAYER_JUMP_ANIMATION_PHASE::NONE);
            }
        }
        else if (_state.m_phase == PLAYER_JUMP_ANIMATION_PHASE::LAND && _isPhaseClipFinished)
        {
            setPhase(PLAYER_JUMP_ANIMATION_PHASE::NONE);
        }
    }
    // 上昇終了・踏み切りクリップ完了・表示時間上限のいずれかで落下段階へ移ります。
    else if (_state.m_phase == PLAYER_JUMP_ANIMATION_PHASE::JUMP)
    {
        if (!isRising || _isPhaseClipFinished || _state.m_phaseElapsedSeconds >= JUMP_TRANSITION_SECONDS)
        {
            setPhase(PLAYER_JUMP_ANIMATION_PHASE::FALL);
        }
    }
    else if (_state.m_phase != PLAYER_JUMP_ANIMATION_PHASE::FALL)
    {
        // 着地中に再び離床した場合も、速度から新しいジャンプまたは落下へ即座に切り替えます。
        if (isRising)
        {
            setPhase(PLAYER_JUMP_ANIMATION_PHASE::JUMP);
        }
        else
        {
            setPhase(PLAYER_JUMP_ANIMATION_PHASE::FALL);
        }
    }

    _state.m_wasGrounded = _isGrounded;
}

// ヒステリシス帯と移動系クリップ集合から移動中か判定する関数
bool PlayerAnimationResolver::IsMovingWithHysteresis(
    float _speed,
    std::string_view _previousClip)
{
    const float absoluteSpeed = std::fabs(_speed);
    if (absoluteSpeed >= RUN_ENTER)
    {
        return true;
    }
    if (absoluteSpeed <= RUN_EXIT)
    {
        return false;
    }
    return std::find(MOVING_CLIPS.begin(), MOVING_CLIPS.end(), _previousClip)
        != MOVING_CLIPS.end();
}

/**
 * @brief 前後左右速度と前回クリップから移動方向を決める関数です。
 * @param[in] _forwardSpeed キャラクター前方を正とするローカル速度です。
 * @param[in] _strafeSpeed キャラクター右方向を正とするローカル速度です。
 * @param[in] _previousClip 前回再生していたクリップ名です。
 * @return ヒステリシスを反映したローカル移動方向です。
 */
PlayerAnimationResolver::LOCOMOTION_DIRECTION
PlayerAnimationResolver::ResolveLocomotionDirection(
    float _forwardSpeed,
    float _strafeSpeed,
    std::string_view _previousClip)
{
    const float absoluteForwardSpeed = std::fabs(_forwardSpeed);
    const float absoluteStrafeSpeed = std::fabs(_strafeSpeed);
    const bool wasStrafing = _previousClip == "WalkLeft"
        || _previousClip == "WalkRight"
        || _previousClip == "AimWalkLeft"
        || _previousClip == "AimWalkRight";
    // 横移動を始める境界と終える境界を分け、斜め入力で方向が頻繁に切り替わるのを防ぎます。
    float strafeRatio = STRAFE_ENTER_RATIO;
    if (wasStrafing)
    {
        strafeRatio = STRAFE_EXIT_RATIO;
    }
    if (absoluteStrafeSpeed > absoluteForwardSpeed * strafeRatio)
    {
        if (_strafeSpeed >= 0.0f)
        {
            return LOCOMOTION_DIRECTION::RIGHT;
        }
        return LOCOMOTION_DIRECTION::LEFT;
    }

    const bool wasMovingBackward = _previousClip == "WalkBack"
        || _previousClip == "AimWalkBack";
    if ((wasMovingBackward && _forwardSpeed < BACKWARD_EXIT)
        || (!wasMovingBackward && _forwardSpeed <= BACKWARD_ENTER))
    {
        return LOCOMOTION_DIRECTION::BACKWARD;
    }
    return LOCOMOTION_DIRECTION::FORWARD;
}

/**
 * @brief 前方速度と前回クリップから走行クリップを選ぶか決める関数です。
 * @param[in] _forwardSpeed キャラクター前方を正とするローカル速度です。
 * @param[in] _previousClip 前回再生していたクリップ名です。
 * @return 走行クリップを選ぶ場合はtrueです。
 */
bool PlayerAnimationResolver::IsRunningWithHysteresis(
    float _forwardSpeed,
    std::string_view _previousClip)
{
    if (_previousClip == "Run" || _previousClip == "AimRun")
    {
        return _forwardSpeed >= RUN_SPEED_EXIT;
    }
    return _forwardSpeed >= RUN_SPEED_ENTER;
}

// 要求クリップから再生候補のフォールバック連鎖を作成する関数
std::vector<std::string_view> PlayerAnimationResolver::BuildFallbackChain(
    std::string_view _clip)
{
    std::vector<std::string_view> chain;
    chain.push_back(_clip);

    const auto appendIfMissing = [&chain](std::string_view _candidate)
    {
        if (std::find(chain.begin(), chain.end(), _candidate) == chain.end())
        {
            chain.push_back(_candidate);
        }
    };

    if (_clip.starts_with("Aim"))
    {
        appendIfMissing(_clip.substr(3));
    }
    // しゃがみ専用素材がない場合は通常歩行へ脚の屈伸を加えます。
    if (_clip == "AimCrouchWalk") appendIfMissing("AimWalk");
    if (_clip == "AimCrouchIdle") appendIfMissing("AimIdle");
    if (_clip.ends_with("CrouchWalk")) appendIfMissing("Walk");
    constexpr std::array<std::string_view, 3> DIRECTION_SUFFIXES{ "Back", "Left", "Right" };
    const auto directionSuffix = std::find_if(
        DIRECTION_SUFFIXES.begin(),
        DIRECTION_SUFFIXES.end(),
        [_clip](std::string_view _suffix) { return _clip.ends_with(_suffix); });
    if (directionSuffix != DIRECTION_SUFFIXES.end())
    {
        const std::string_view withoutDirection = _clip.substr(0, _clip.size() - directionSuffix->size());
        appendIfMissing(withoutDirection);
        if (withoutDirection.starts_with("Aim"))
        {
            appendIfMissing(withoutDirection.substr(3));
        }
    }
    if (std::find(MOVING_CLIPS.begin(), MOVING_CLIPS.end(), _clip) != MOVING_CLIPS.end())
    {
        appendIfMissing("Run");
    }
    appendIfMissing("Idle");
    return chain;
}

// 個別設定がないプレイヤー動作では、生存中の待機・移動も装備を手に持ち続けます。
bool PlayerAnimationResolver::IsWeaponVisibleClip(std::string_view _clip)
{
    return _clip.starts_with("Aim") || (_clip != "Death"
        && std::find(PLAYER_CLIP_NAMES.begin(), PLAYER_CLIP_NAMES.end(), _clip) != PLAYER_CLIP_NAMES.end());
}
