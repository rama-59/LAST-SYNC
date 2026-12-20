// 【自分の操作を待ち時間なく表示する仕組み】
// SubmitCommandは入力を保存すると同時に、サーバー返答を待たずローカルで移動を計算します。
// Reconcileはサーバーの確定状態へ戻し、まだサーバーが処理していない入力だけをもう一度適用します。
// 例: 入力1～5を予測済みで、サーバーが3まで処理済みなら、確定状態に4と5を再適用します。
//
// 【ゲーム状態と描画状態】
// GetTransformはゲーム内の計算用、RenderTransformは画面に見せるための別の位置・向きです。
// 計算用は再計算結果へ直ちに合わせ、描画用だけUpdateで近づけることで小さな補正の跳ねを抑えます。
// 大きな位置誤差は補間せず即時反映します。補正中の追加入力は描画位置と補正目標の両方へ進めます。

#include "LocalPlayerPrediction.h"
#include "HKGameShared/World/PlayerStateComponent.h"

#include <algorithm>
#include <cmath>

#include "06-World/GameObject.h"

#include "HKGameShared/World/Simulation.h"

namespace
{
    constexpr float SCALE_CORRECTION_THRESHOLD = 0.001f;
    constexpr float ROTATION_CORRECTION_DOT_THRESHOLD = 0.99999f;

    // 2つのベクトルの各成分が許容差を超えているか確認する関数
    // X・Y・Zそれぞれの差の絶対値を調べ、1成分でも指定閾値を超えればtrueを返します。
    bool IsVectorCorrectionRequired(
        const Vector3& _current,
        const Vector3& _target,
        float _threshold)
    {
        return std::abs(_current.x - _target.x) > _threshold
            || std::abs(_current.y - _target.y) > _threshold
            || std::abs(_current.z - _target.z) > _threshold;
    }

    // 2つの回転が描画補正を必要とする差か確認する関数
    // クォータニオンの内積の絶対値を閾値と比較し、符号違いで同じ回転を補正対象にしないようにします。
    bool IsRotationCorrectionRequired(
        const Quaternion& _current,
        const Quaternion& _target)
    {
        // qと-qは同じ回転を表すため、内積の絶対値で向きの差だけを判定します。
        const float absoluteDot = std::abs(
            _current.x * _target.x
            + _current.y * _target.y
            + _current.z * _target.z
            + _current.w * _target.w);
        return absoluteDot < ROTATION_CORRECTION_DOT_THRESHOLD;
    }

    // 予測結果と再計算結果に位置以外の描画補正が必要か確認する関数
    // 回転と拡大率の差をそれぞれ検査し、どちらかが許容差を超えるかを返します。
    bool IsTransformCorrectionRequired(
        const Transform& _predicted,
        const Transform& _reconciled)
    {
        return IsRotationCorrectionRequired(_predicted.m_rotation, _reconciled.m_rotation)
            || IsVectorCorrectionRequired(
                _predicted.m_scale,
                _reconciled.m_scale,
                SCALE_CORRECTION_THRESHOLD);
    }
}

// 入力を未確認キューへ追加して即時予測する関数
// 通番と時間幅を検証して入力を保存し、対象があれば移動を計算します。描画補正中は表示と補正目標も進めます。
void LocalPlayerPrediction::SubmitCommand(
    GameObject* _object,
    const PlayerCommand& _command,
    float _fixedDeltaTime,
    const StaticFieldCollision* _staticFieldCollision,
    std::chrono::milliseconds _snapshotInterval,
    std::chrono::steady_clock::time_point _now,
    std::chrono::milliseconds _rtt)
{
    // 無効な時間幅と重複・逆順の入力を除き、予測履歴を通番の昇順に保ちます。
    if (_command.m_commandSequence == 0
        || !std::isfinite(_fixedDeltaTime)
        || _fixedDeltaTime <= 0.0f
        || _command.m_commandSequence <= m_lastSentSequence)
    {
        return;
    }

    // 初回は自分が送った最初の番号から監視し、前の試合の遅着確認を除外します。
    if (m_lastSentSequence == 0)
    {
        m_lastConfirmedSequence = _command.m_commandSequence - 1;
    }
    if (!m_lastProgressTime || m_lastSentSequence == m_lastConfirmedSequence)
    {
        // 送信開始時だけ、通常の確認待ちに既知の往復遅延を見込みます。
        m_lastProgressTime = _now + (std::max)(_rtt - std::chrono::milliseconds{ 50 }, std::chrono::milliseconds::zero());
    }
    m_lastSentSequence = _command.m_commandSequence;

    // 低頻度配信では通常の配信間隔に余裕を持たせます。停止中も送信側の通番は進みます。
    const auto warningDelay = (std::max)(WARNING_DELAY, _snapshotInterval + std::chrono::milliseconds{ 50 });
    const auto elapsed = _now - *m_lastProgressTime;
    if (m_confirmationState == INPUT_CONFIRMATION_STATE::STALLED
        || elapsed >= (std::max)(STOP_DELAY, warningDelay * 2)
        || m_pendingCommands.size() >= MAX_PREDICTED_COMMANDS)
    {
        m_confirmationState = INPUT_CONFIRMATION_STATE::STALLED;
        m_pendingCommands.clear();
        m_isCorrectionActive = false;
        return;
    }
    m_confirmationState = elapsed >= warningDelay
        ? INPUT_CONFIRMATION_STATE::DELAYED : INPUT_CONFIRMATION_STATE::NORMAL;

    // objectがまだ生成されていなくても入力履歴は残します。オブジェクトがない間は即時の移動計算だけ省きます。
    m_pendingCommands.push_back(_command);
    if (_object == nullptr)
    {
        return;
    }

    // サーバーと共通の移動計算で即時予測します。補正中の描画も同じ状態から進めるため、更新前の運動状態を残します。
    const PlayerMotionState previousMotionState = GetPlayerMotionState(*_object);
    Simulation::ApplyPlayerCommandToTransform(
        _object->GetTransform(),
        GetPlayerMotionState(*_object),
        _command,
        _fixedDeltaTime,
        _staticFieldCollision);

    if (!m_isCorrectionActive)
    {
        _object->ClearRenderTransform();
        return;
    }

    // 補正中も表示側と補正目標の両方へ同じ入力を進め、操作による移動が補正で相殺されるのを避けます。
    Transform renderTransform = _object->GetRenderTransform();
    PlayerMotionState renderMotionState = previousMotionState;
    Simulation::ApplyPlayerCommandToTransform(
        renderTransform,
        renderMotionState,
        _command,
        _fixedDeltaTime,
        _staticFieldCollision);
    renderMotionState = previousMotionState;
    Simulation::ApplyPlayerCommandToTransform(
        m_correctionTarget,
        renderMotionState,
        _command,
        _fixedDeltaTime,
        _staticFieldCollision);
    _object->SetRenderTransform(renderTransform);
}

// サーバー状態を基準に未確認入力を再適用する関数
// 処理済み入力を捨て、サーバーの位置・運動状態から未確認入力を再計算します。大きな誤差は即反映します。
void LocalPlayerPrediction::Reconcile(
    GameObject& _object,
    const Transform& _serverTransform,
    const PlayerMotionState& _serverMotionState,
    std::uint32_t _lastProcessedCommandSequence,
    float _fixedDeltaTime,
    const StaticFieldCollision* _staticFieldCollision,
    std::chrono::steady_clock::time_point _now)
{
    // 同じ入力番号を含むSnapshotやPingが届き続けても、上りの停滞は解消していません。
    if (_lastProcessedCommandSequence > m_lastConfirmedSequence
        && _lastProcessedCommandSequence <= m_lastSentSequence)
    {
        m_lastConfirmedSequence = _lastProcessedCommandSequence;
        if (m_lastProgressTime) m_lastProgressTime = _now;
        m_confirmationState = INPUT_CONFIRMATION_STATE::NORMAL;
    }
    else if (m_confirmationState == INPUT_CONFIRMATION_STATE::STALLED)
    {
        return;
    }

    const Transform predictedTransform = _object.GetTransform();
    const Transform previousRenderTransform = _object.GetRenderTransform();

    // サーバー処理済みの入力は除き、それより新しい入力だけを確定状態へ再適用します。
    while (!m_pendingCommands.empty()
        && m_pendingCommands.front().m_commandSequence <= _lastProcessedCommandSequence)
    {
        m_pendingCommands.pop_front();
    }

    // 現在の予測位置へ追加するのではなく、サーバー位置と速度を出発点に計算し直します。
    // 予測位置へ再適用すると同じ移動を二重に足してしまいます。
    Transform reconciledTransform = _serverTransform;
    PlayerMotionState reconciledMotionState = _serverMotionState;
    for (const PlayerCommand& command : m_pendingCommands)
    {
        Simulation::ApplyPlayerCommandToTransform(
            reconciledTransform,
            reconciledMotionState,
            command,
            _fixedDeltaTime,
            _staticFieldCollision);
    }

    // ゲーム内の状態は再計算結果へ即時更新し、見た目のずれだけを別のRenderTransformで吸収します。
    _object.GetTransform() = reconciledTransform;
    GetPlayerMotionState(_object) = reconciledMotionState;

    const float positionError =
        (reconciledTransform.m_position - predictedTransform.m_position).Length();

    // 大きな不一致、死亡、リスポーン相当の移動は補間せず権威状態を即時表示します。
    if (positionError >= IMMEDIATE_CORRECTION_DISTANCE)
    {
        m_isCorrectionActive = false;
        _object.ClearRenderTransform();
        return;
    }

    // 補正を始める距離と終える距離を分け、小さな位置誤差で補正の開始・停止を繰り返さないようにします。
    if (!m_isCorrectionActive
        && positionError < CORRECTION_START_DISTANCE
        && !IsTransformCorrectionRequired(predictedTransform, reconciledTransform))
    {
        return;
    }

    if (!m_isCorrectionActive)
    {
        // 新しい補正の開始点は直前に画面へ出していた姿勢です。計算用Transformは既に補正後なので使いません。
        _object.SetRenderTransform(previousRenderTransform);
    }
    m_correctionTarget = reconciledTransform;
    m_isCorrectionActive = true;
}

// 描画Transformを補正後位置へ進める関数
// 表示位置を上限速度で補正目標へ近づけ、回転・拡大率も補間します。残距離が閾値以下なら補正を終えます。
void LocalPlayerPrediction::Update(GameObject& _object, float _deltaTime)
{
    if (!m_isCorrectionActive
        || !std::isfinite(_deltaTime)
        || _deltaTime <= 0.0f)
    {
        return;
    }

    const Transform currentRenderTransform = _object.GetRenderTransform();
    const Vector3 correction =
        m_correctionTarget.m_position - currentRenderTransform.m_position;
    const float correctionDistance = correction.Length();
    // 残るずれが十分小さくなったら描画専用の上書きを解除し、正式な姿勢の表示へ戻します。
    if (correctionDistance <= CORRECTION_STOP_DISTANCE)
    {
        m_isCorrectionActive = false;
        _object.ClearRenderTransform();
        return;
    }

    // 残距離を越えない補正量に制限し、フレーム時間が長い場合も目標を通り過ぎないようにします。
    const float correctionStep = (std::min)(
        correctionDistance,
        MAX_CORRECTION_SPEED * _deltaTime);
    Transform renderTransform = currentRenderTransform;
    renderTransform.m_position += correction / correctionDistance * correctionStep;
    // 位置の速度制限とは別に、向きと拡大率をフレーム時間に応じた割合で目標へ近づけます。
    const float rotationRatio = (std::min)(_deltaTime * 10.0f, 1.0f);
    renderTransform.m_rotation = Quaternion::Slerp(
        currentRenderTransform.m_rotation,
        m_correctionTarget.m_rotation,
        rotationRatio);
    renderTransform.m_scale = Vector3::Lerp(
        currentRenderTransform.m_scale,
        m_correctionTarget.m_scale,
        rotationRatio);
    _object.SetRenderTransform(renderTransform);
}

// メニュー中の経過時間を除きます。停止済みの場合は新しい入力確認だけで解除します。
void LocalPlayerPrediction::PauseConfirmationTimer()
{
    m_lastProgressTime.reset();
    if (m_confirmationState != INPUT_CONFIRMATION_STATE::STALLED)
    {
        m_confirmationState = INPUT_CONFIRMATION_STATE::NORMAL;
    }
}

// 予測状態を初期化する関数
// 未確認入力をすべて消し、描画補正の目標と有効フラグを初期状態へ戻します。
void LocalPlayerPrediction::Reset()
{
    m_lastSentSequence = 0;
    m_lastConfirmedSequence = 0;
    m_lastProgressTime = {};
    m_confirmationState = INPUT_CONFIRMATION_STATE::NORMAL;
    m_pendingCommands.clear();
    m_correctionTarget = {};
    m_isCorrectionActive = false;
}

// 未確認入力数を取得する関数
// サーバーで処理済みと確認できていない入力履歴の件数を返します。
std::size_t LocalPlayerPrediction::GetPendingCommandCount() const
{
    return m_pendingCommands.size();
}

// サーバー結果への描画補正中か確認する関数
// 描画Transformを再計算結果へ近づける補正フラグの現在値を返します。
bool LocalPlayerPrediction::IsCorrectionActive() const
{
    return m_isCorrectionActive;
}

