#include "SceneCamera.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;
}

// 旋回カメラを初期状態で生成する関数
SceneCamera::SceneCamera()
{
    Update();
}

// カメラを更新する関数
void SceneCamera::Update()
{
    const float yawRadians = m_yawDegrees * DEGREES_TO_RADIANS;
    const float pitchRadians = m_pitchDegrees * DEGREES_TO_RADIANS;
    const float horizontalLength = std::cos(pitchRadians);
    const DirectX::XMFLOAT3 forward{
        std::sin(yawRadians) * horizontalLength,
        std::sin(pitchRadians),
        std::cos(yawRadians) * horizontalLength
    };

    if (m_viewMode == CAMERA_VIEW_MODE::FIRST_PERSON)
    {
        m_pos = m_target;
        m_look = DirectX::XMFLOAT3{
            m_target.x + forward.x,
            m_target.y + forward.y,
            m_target.z + forward.z
        };
    }
    else
    {
        m_look = m_target;
        m_pos = DirectX::XMFLOAT3{
            m_target.x - forward.x * m_distance,
            m_target.y - forward.y * m_distance,
            m_target.z - forward.z * m_distance
        };
    }
}

// カメラを指定角度だけ旋回する関数
void SceneCamera::Rotate(float _yawDeltaDegrees, float _pitchDeltaDegrees)
{
    m_yawDegrees += _yawDeltaDegrees;
    m_pitchDegrees = std::clamp(
        m_pitchDegrees + _pitchDeltaDegrees,
        MIN_PITCH_DEGREES,
        MAX_PITCH_DEGREES);

    if (m_yawDegrees > 180.0f)
    {
        m_yawDegrees -= 360.0f;
    }
    else if (m_yawDegrees < -180.0f)
    {
        m_yawDegrees += 360.0f;
    }

    Update();
}

// カメラと注視点の距離を変更する関数
void SceneCamera::Zoom(float _distanceDelta)
{
    m_distance = std::clamp(m_distance + _distanceDelta, MIN_DISTANCE, MAX_DISTANCE);
    Update();
}

/**
 * @brief 一人称と三人称の表示視点を切り替えます。
 * @return 切り替え後の表示視点です。
 */
CAMERA_VIEW_MODE SceneCamera::ToggleViewMode()
{
    if (m_viewMode == CAMERA_VIEW_MODE::FIRST_PERSON)
    {
        m_viewMode = CAMERA_VIEW_MODE::THIRD_PERSON;
    }
    else
    {
        m_viewMode = CAMERA_VIEW_MODE::FIRST_PERSON;
    }
    if (m_viewMode == CAMERA_VIEW_MODE::FIRST_PERSON)
    {
        m_target = m_targetDestination;
    }
    Update();
    return m_viewMode;
}

/**
 * @brief カメラの表示視点を設定します。
 * @param[in] _viewMode 設定する表示視点です。
 */
void SceneCamera::SetViewMode(CAMERA_VIEW_MODE _viewMode)
{
    if (_viewMode != CAMERA_VIEW_MODE::FIRST_PERSON
        && _viewMode != CAMERA_VIEW_MODE::THIRD_PERSON)
    {
        return;
    }

    m_viewMode = _viewMode;
    if (m_viewMode == CAMERA_VIEW_MODE::FIRST_PERSON)
    {
        m_target = m_targetDestination;
    }
    Update();
}

/**
 * @brief 現在のカメラ表示視点を取得します。
 * @return 現在の表示視点です。
 */
CAMERA_VIEW_MODE SceneCamera::GetViewMode() const
{
    return m_viewMode;
}

// カメラの注視点を設定する関数
void SceneCamera::SetTarget(const DirectX::XMFLOAT3& _target)
{
    m_target = _target;
    m_targetDestination = _target;
    Update();
}

/**
 * @brief カメラが追従する注視点の絶対座標を設定する関数です。
 * @param[in] _target プレイヤー位置から算出したワールド座標系の注視点です。
 */
void SceneCamera::SetFollowTarget(const DirectX::XMFLOAT3& _target)
{
    m_targetDestination = _target;
    if (m_viewMode == CAMERA_VIEW_MODE::FIRST_PERSON)
    {
        m_target = _target;
        Update();
    }
}

// カメラ注視点を追従先へ滑らかに近づける関数
void SceneCamera::UpdateFollow(float _deltaTime)
{
    if (!std::isfinite(_deltaTime) || _deltaTime <= 0.0f)
    {
        return;
    }

    if (m_viewMode == CAMERA_VIEW_MODE::FIRST_PERSON)
    {
        m_target = m_targetDestination;
        Update();
        return;
    }

    const float interpolationRatio = 1.0f - std::exp(-FOLLOW_SMOOTH_SPEED * _deltaTime);
    m_target.x += (m_targetDestination.x - m_target.x) * interpolationRatio;
    m_target.y += (m_targetDestination.y - m_target.y) * interpolationRatio;
    m_target.z += (m_targetDestination.z - m_target.z) * interpolationRatio;
    Update();
}

// カメラの注視点をワールド座標系で平行移動する関数
void SceneCamera::MoveTarget(const DirectX::XMFLOAT3& _worldDelta)
{
    if (!std::isfinite(_worldDelta.x)
        || !std::isfinite(_worldDelta.y)
        || !std::isfinite(_worldDelta.z))
    {
        return;
    }

    m_target.x += _worldDelta.x;
    m_target.y += _worldDelta.y;
    m_target.z += _worldDelta.z;
    m_targetDestination.x += _worldDelta.x;
    m_targetDestination.y += _worldDelta.y;
    m_targetDestination.z += _worldDelta.z;
    Update();
}

// カメラの水平方向の前方ベクトルを取得する関数
DirectX::XMFLOAT3 SceneCamera::GetHorizontalForward() const
{
    const float yawRadians = m_yawDegrees * DEGREES_TO_RADIANS;
    return DirectX::XMFLOAT3{ std::sin(yawRadians), 0.0f, std::cos(yawRadians) };
}

// カメラの水平方向の右ベクトルを取得する関数
DirectX::XMFLOAT3 SceneCamera::GetHorizontalRight() const
{
    const float yawRadians = m_yawDegrees * DEGREES_TO_RADIANS;
    return DirectX::XMFLOAT3{ std::cos(yawRadians), 0.0f, -std::sin(yawRadians) };
}

/**
 * @brief カメラの水平方向の旋回角度を取得します。
 * @return Yaw角度を度数法で返します。
 */
float SceneCamera::GetYawDegrees() const
{
    return m_yawDegrees;
}

/**
 * @brief カメラの垂直方向の旋回角度を取得します。
 * @return Pitch角度を度数法で返します。
 */
float SceneCamera::GetPitchDegrees() const
{
    return m_pitchDegrees;
}

// 画面比率を設定する関数
void SceneCamera::SetAspect(int _clientWidth, int _clientHeight)
{
    if (_clientWidth <= 0 || _clientHeight <= 0)
    {
        return;
    }

    m_aspect = static_cast<float>(_clientWidth) / static_cast<float>(_clientHeight);
}

