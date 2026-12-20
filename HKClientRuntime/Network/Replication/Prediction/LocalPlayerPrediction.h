#pragma once

#include "HKGameShared/World/PlayerState.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

#include "HKGameShared/Input/PlayerCommand.h"
#include "06-World/Transform.h"

class GameObject;
class StaticFieldCollision;

/** @brief 自分の移動入力に対するサーバー確認の進み具合です。 */
enum class INPUT_CONFIRMATION_STATE { NORMAL, DELAYED, STALLED };

/**
 * @brief ローカルプレイヤーの入力予測とサーバー結果への補正を管理します。
 */
class LocalPlayerPrediction
{
public:
    /**
     * @brief 入力を未確認キューへ追加し、存在するプレイヤーへ即時反映します。
     * @details 通番と時間幅を検証して入力を保存し、対象があれば移動を計算します。描画補正中は表示と補正目標も進めます。
     * @param[in,out] _object 予測対象です。まだ生成されていない場合はnullptrです。
     * @param[in] _command サーバーへ送信した入力です。
     * @param[in] _fixedDeltaTime 1固定更新の経過時間です。
     * @param[in] _staticFieldCollision 予測へ使う静的フィールド衝突です。
     * @param[in] _snapshotInterval サーバーが設定した通常の配信間隔です。
     * @param[in] _now 入力を送信した単調時計の時刻です。
     * @param[in] _rtt 入力を送り始めたときの確認待ちに使う往復時間です。
     */
    void SubmitCommand(
        GameObject* _object,
        const PlayerCommand& _command,
        float _fixedDeltaTime,
        const StaticFieldCollision* _staticFieldCollision = nullptr,
        std::chrono::milliseconds _snapshotInterval = std::chrono::milliseconds{ 50 },
        std::chrono::steady_clock::time_point _now = std::chrono::steady_clock::now(),
        std::chrono::milliseconds _rtt = {});

    /**
     * @brief サーバー状態を基準に未確認入力を再適用し、描画補正を開始します。
     * @details 処理済み入力を捨て、サーバーの位置・運動状態から未確認入力を再計算します。大きな誤差は即反映します。
     * @param[in,out] _object 補正対象のプレイヤーです。
     * @param[in] _serverTransform サーバーで確定したTransformです。
     * @param[in] _serverMotionState サーバーで確定した物理状態です。
     * @param[in] _lastProcessedCommandSequence サーバーが処理済みの最終入力番号です。
     * @param[in] _fixedDeltaTime 入力再適用に使う固定更新時間です。
     * @param[in] _staticFieldCollision 再計算へ使う静的フィールド衝突です。
     * @param[in] _now 確定状態を反映する単調時計の時刻です。
     */
    void Reconcile(
        GameObject& _object,
        const Transform& _serverTransform,
        const PlayerMotionState& _serverMotionState,
        std::uint32_t _lastProcessedCommandSequence,
        float _fixedDeltaTime,
        const StaticFieldCollision* _staticFieldCollision = nullptr,
        std::chrono::steady_clock::time_point _now = std::chrono::steady_clock::now());

    /** @brief 移動予測の警告・停止状態を返します。 */
    INPUT_CONFIRMATION_STATE GetConfirmationState() const { return m_confirmationState; }

    /** @brief メニュー操作中は送信済み入力を残し、確認の待ち時間だけを計り直します。 */
    void PauseConfirmationTimer();

    /**
     * @brief 描画Transformを予測位置から補正後位置へ進めます。
     * @details 表示位置を上限速度で補正目標へ近づけ、回転・拡大率も補間します。残距離が閾値以下なら補正を終えます。
     * @param[in,out] _object 補正対象のプレイヤーです。
     * @param[in] _deltaTime 前回描画フレームからの経過時間です。
     */
    void Update(GameObject& _object, float _deltaTime);

    /**
     * @brief 未確認入力と描画補正状態を初期化します。
     * @details 未確認入力をすべて消し、描画補正の目標と有効フラグを初期状態へ戻します。
     */
    void Reset();

    /**
     * @brief サーバー確認待ちの入力数を取得します。
     * @details サーバーで処理済みと確認できていない入力履歴の件数を返します。
     * @return 未確認入力数を返します。
     */
    std::size_t GetPendingCommandCount() const;

    /**
     * @brief サーバー結果への描画補正中か確認します。
     * @details 描画Transformを再計算結果へ近づける補正フラグの現在値を返します。
     * @return 補正中ならtrueを返します。
     */
    bool IsCorrectionActive() const;

private:
    // 最長1秒の配信間隔でも通常の確認待ちを収め、異常時の再計算量を制限します。
    static constexpr std::size_t MAX_PREDICTED_COMMANDS = 180;
    static constexpr std::chrono::milliseconds WARNING_DELAY{ 150 };
    static constexpr std::chrono::milliseconds STOP_DELAY{ 300 };
    std::optional<std::chrono::steady_clock::time_point> m_lastProgressTime;
    std::uint32_t m_lastSentSequence = 0;
    std::uint32_t m_lastConfirmedSequence = 0;
    INPUT_CONFIRMATION_STATE m_confirmationState = INPUT_CONFIRMATION_STATE::NORMAL;

    static constexpr float CORRECTION_START_DISTANCE = 0.1f;
    static constexpr float CORRECTION_STOP_DISTANCE = 0.05f;
    static constexpr float IMMEDIATE_CORRECTION_DISTANCE = 0.5f;
    static constexpr float MAX_CORRECTION_SPEED = 2.5f;

    std::deque<PlayerCommand> m_pendingCommands; //!< サーバー確認待ちの入力一覧です。
    Transform m_correctionTarget; //!< 描画補正の目標Transformです。
    bool m_isCorrectionActive = false; //!< 描画補正中ならtrueです。
};

