#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <vector>

#include "HKGameShared/World/PlayerState.h"

#include "12-Network/BattleProtocolContract.h"
#include "HKGameShared/Physics/PlayerBody.h"

// 当たり判定と共通の屈伸の進行度です。途中で反転しても同じ曲線を逆にたどります。
struct PlayerCrouchAnimation
{
    static constexpr float DURATION = BattleProtocolContract::CrouchTicks / 60.0f;
    float phase = -1.0f; // 初表示では登場前の立ち姿勢を作りません。

    // 描画の経過秒だけ目標姿勢へ進めます。初回は受け取った姿勢に合わせます。
    void Advance(bool crouching, float seconds)
    {
        if (phase < 0.0f) phase = crouching ? 1.0f : 0.0f;
        else if (std::isfinite(seconds) && seconds > 0.0f)
        {
            const float delta = seconds / DURATION;
            phase = std::clamp(phase + (crouching ? delta : -delta), 0.0f, 1.0f);
        }
    }

    // 立位としゃがみの両端で速度がゼロになるように補間します。
    float Weight() const
    {
        return PlayerBody::CrouchWeight(phase * BattleProtocolContract::CrouchTicks);
    }
};

/** @brief ジャンプ表示で要求する段階です。 */
enum class PLAYER_JUMP_ANIMATION_PHASE
{
    NONE, //!< ジャンプ表示を要求していません。
    JUMP, //!< 跳び上がりの一回再生です。
    FALL, //!< 空中滞在中のループ再生です。
    LAND, //!< 着地の一回再生です。
};

/** @brief プレイヤーごとに保持するジャンプ表示の遷移状態です。 */
struct PlayerJumpAnimationState
{
    PLAYER_JUMP_ANIMATION_PHASE m_phase = PLAYER_JUMP_ANIMATION_PHASE::NONE; //!< 現在要求中のジャンプ段階です。
    bool m_hasGroundState = false; //!< 接地状態を一度観測済みならtrueです。
    bool m_wasGrounded = true; //!< 前回観測した接地状態です。
    float m_phaseElapsedSeconds = 0.0f; //!< 現在段階の経過秒数です。
};

/** @brief 他プレイヤーの表示位置から推定する上下移動状態です。 */
struct RemotePlayerMotionEstimate
{
    float verticalVelocity = 0.0f; //!< 平滑化した表示位置の上下速度[m/s]です。
    bool isGrounded = false;
    bool isInitialized = false;
};

/** @brief プレイヤー表示状態から再生クリップを選ぶ入力です。 */
struct PlayerAnimInput
{
    bool m_isMotionInitialized = true; //!< 初回の接地確認が完了していればtrueです。
    float m_horizontalSpeed = 0.0f; //!< 補間後表示位置から求めた水平速度です。
    bool m_isGrounded = true; //!< 接地中ならtrueです。
    float m_verticalVelocity = 0.0f; //!< サーバー同期済みのY速度です。
    PLAYER_LIFE_STATE m_lifeState = PLAYER_LIFE_STATE::ALIVE; //!< 生存状態です。
    bool m_isReloading = false; //!< リロード中ならtrueです。
    std::string_view m_previousClip = "Idle"; //!< ヒステリシス帯で維持する前回クリップです。
    bool m_isAiming = false; //!< ADS中ならtrueです。表示専用です。
    bool m_isCrouching = false; //!< しゃがみ中ならtrueです。表示専用です。
    float m_forwardSpeed = 0.0f; //!< キャラクター前方を正とするローカル速度[m/s]です。
    float m_strafeSpeed = 0.0f; //!< キャラクター右方向を正とするローカル速度[m/s]です。
    PLAYER_JUMP_ANIMATION_PHASE m_jumpPhase = PLAYER_JUMP_ANIMATION_PHASE::NONE; //!< 共有ジャンプ状態機械が要求する段階です。
};

/** @brief プレイヤーに要求するクリップとループ設定です。 */
struct PlayerAnimOutput
{
    const char* m_clip = "Idle"; //!< 要求クリップ名です。
    bool m_loop = true; //!< ループする場合はtrueです。
};

/** @brief 移動状態から再生するときだけ適用する開始位置と速度です。 */
struct PlayerAnimPlayback
{
    double m_startTimeSeconds = 0.0; //!< 元クリップ内の開始位置です。
    float m_clipSpeed = 1.0f; //!< ユーザー指定速度に掛けるクリップ固有の倍率です。
    float m_blendSeconds = 0.10f; //!< 前の姿勢から接続する秒数です。
};

namespace PlayerAnimationResolver
{
    // 空中で代替クリップを再生する場合も、地上用の脚補正でジャンプ姿勢を崩さない。
    inline float ResolveCrouchIKWeight(float _weight, bool _isGrounded,
        PLAYER_JUMP_ANIMATION_PHASE _jumpPhase, std::string_view _clip)
    {
        if (!_isGrounded)
        {
            return 0.0f;
        }
        if (_jumpPhase != PLAYER_JUMP_ANIMATION_PHASE::NONE)
        {
            return 0.0f;
        }

        // 専用クリップは既に腰と脚を曲げているため、二重に補正しない。
        constexpr std::string_view CROUCH_CLIPS[] = {
            "CrouchIdle", "CrouchWalk", "AimCrouchIdle", "AimCrouchWalk"
        };
        for (const auto clip : CROUCH_CLIPS)
        {
            if (_clip == clip)
            {
                return 0.0f;
            }
        }
        return _weight;
    }

    inline constexpr float JUMP_TRANSITION_SECONDS = 0.18f; //!< 離陸から空中姿勢へ移るまでの最大秒数です。
    inline constexpr double JUMP_START_TIME_RATIO = 0.5; //!< Jump_Upの前半の溜めを省き、16フレーム中8フレーム目から開始します。

    /** @brief 表示位置の移動と足元の衝突結果から、描画専用の上下移動状態を推定します。 */
    void EstimateRemoteMotion(
        RemotePlayerMotionEstimate& _estimate,
        float _verticalDistance,
        float _movementDistance,
        float _deltaSeconds,
        bool _hasPreviousPosition,
        bool _isGroundProbeAvailable,
        bool _isGroundDetected);
    /** @brief プレイヤーモデルへ兄弟ファイル規約で読み込むクリップ名の一覧です。 */
    inline constexpr std::array<std::string_view, 24> PLAYER_CLIP_NAMES{
        "Idle", "Run", "Walk", "WalkBack", "WalkLeft", "WalkRight",
        "AimIdle", "AimWalk", "AimRun", "AimWalkBack", "AimWalkLeft", "AimWalkRight",
        "CrouchIdle", "CrouchWalk", "AimCrouchIdle", "AimCrouchWalk",
        "Jump", "Fall", "Land", "Reload", "AimReload", "Fire", "Hit", "Death"};

    inline constexpr float RUN_ENTER = 0.6f; //!< Runへ入る水平速度です。
    inline constexpr float RUN_EXIT = 0.3f; //!< Idleへ戻る水平速度です。
    inline constexpr float STRAFE_ENTER_RATIO = 1.2f; //!< 横移動クリップへ入る左右/前後速度比です。
    inline constexpr float STRAFE_EXIT_RATIO = 0.8f; //!< 横移動クリップを抜ける左右/前後速度比です。
    inline constexpr float BACKWARD_ENTER = -0.3f; //!< 後退クリップへ入る前後速度[m/s]です。
    inline constexpr float BACKWARD_EXIT = -0.1f; //!< 後退クリップを抜ける前後速度[m/s]です。
    inline constexpr float RUN_SPEED_ENTER = 3.0f; //!< 前進走行クリップへ入る前方速度[m/s]です。
    inline constexpr float RUN_SPEED_EXIT = 2.5f; //!< 前進歩行クリップへ戻る前方速度[m/s]です。
    inline constexpr std::array<std::string_view, 12> MOVING_CLIPS{
        "Run", "Walk", "WalkBack", "WalkLeft", "WalkRight",
        "AimRun", "AimWalk", "AimWalkBack", "AimWalkLeft", "AimWalkRight",
        "CrouchWalk", "AimCrouchWalk"}; //!< ヒステリシスで移動中として扱うクリップです。

    /** @brief キャラクターのローカル移動方向です。 */
    enum class LOCOMOTION_DIRECTION
    {
        FORWARD, //!< キャラクター前方です。
        BACKWARD, //!< キャラクター後方です。
        LEFT, //!< キャラクター左方向です。
        RIGHT, //!< キャラクター右方向です。
    };

    /** @brief 同期済み状態と表示速度からクリップを選びます。 @param[in] _input 判定入力です。 @return 優先度を反映したクリップです。 */
    // 未初期化・死亡・空中・着地・リロードを優先し、それ以外は照準状態と移動方向・速度に応じた動作を返します。
    PlayerAnimOutput Resolve(const PlayerAnimInput& _input);

    /** @brief 移動再生の開始位置と速度を求めます。 @param[in] _requestedClip 要求クリップです。 @param[in] _resolvedClip 実際に再生するクリップです。 @param[in] _durationSeconds 元クリップの長さです。 @param[in] _isSprinting 地上でダッシュ中かどうかです。 @return 代替クリップを加速しない再生設定です。 */
    PlayerAnimPlayback ResolvePlayback(
        std::string_view _requestedClip, std::string_view _resolvedClip, double _durationSeconds,
        bool _isSprinting = false);

    /**
     * @brief 接地状態と再生完了通知から共有ジャンプ段階を更新します。
     * @details 接地の変化・上昇速度・経過時間・再生完了を使ってJump・Fall・Landを切り替え、段階ごとの時間を管理します。
     * @param[in,out] _state プレイヤーごとのジャンプ遷移状態です。
     * @param[in] _deltaSeconds 前回更新からの経過秒数です。有限でない値は0秒として扱います。
     * @param[in] _isMotionInitialized 初回の接地確認が完了していればtrueです。
     * @param[in] _isAlive 生存中ならtrueです。
     * @param[in] _isGrounded 現在接地中ならtrueです。
     * @param[in] _verticalVelocity 現在のY速度です。
     * @param[in] _isPhaseClipFinished 現在段階の実クリップが完了していればtrueです。
     * @param[in] _isLandingAvailable Landクリップを再生できるならtrueです。
     */
    void AdvanceJumpAnimation(
        PlayerJumpAnimationState& _state,
        float _deltaSeconds,
        bool _isMotionInitialized,
        bool _isAlive,
        bool _isGrounded,
        float _verticalVelocity,
        bool _isPhaseClipFinished,
        bool _isLandingAvailable);

    /** @brief ヒステリシス付きで移動中か判定します。 @param[in] _speed 水平速度です。 @param[in] _previousClip 前回クリップです。 @return 移動中ならtrueです。 */
    bool IsMovingWithHysteresis(float _speed, std::string_view _previousClip);

    /**
     * @brief 前後左右速度と前回クリップから移動方向を決めます。
     * @param[in] _forwardSpeed キャラクター前方を正とするローカル速度です。
     * @param[in] _strafeSpeed キャラクター右方向を正とするローカル速度です。
     * @param[in] _previousClip 前回再生していたクリップ名です。
     * @return ヒステリシスを反映したローカル移動方向です。
     */
    LOCOMOTION_DIRECTION ResolveLocomotionDirection(
        float _forwardSpeed,
        float _strafeSpeed,
        std::string_view _previousClip);

    /**
     * @brief 前方速度と前回クリップから走行クリップを選ぶか決めます。
     * @param[in] _forwardSpeed キャラクター前方を正とするローカル速度です。
     * @param[in] _previousClip 前回再生していたクリップ名です。
     * @return 走行クリップを選ぶ場合はtrueです。
     */
    bool IsRunningWithHysteresis(float _forwardSpeed, std::string_view _previousClip);

    /** @brief 要求クリップが無い場合に順に試す代替名を返します。 @param[in] _clip 要求クリップ名です。 @return 先頭が要求クリップ本体の候補列です。 */
    std::vector<std::string_view> BuildFallbackChain(std::string_view _clip);

    /** @brief クリップ別設定がない場合の武器表示を判定します。 @param[in] _clip クリップ名です。 @return 装備を表示する動作ならtrueです。 */
    bool IsWeaponVisibleClip(std::string_view _clip);
}
