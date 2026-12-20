#pragma once

#include <cstdint>

#include "CameraBase.h"

/**
 * @brief プレイヤーカメラの表示視点を表します。
 */
enum class CAMERA_VIEW_MODE : std::uint8_t
{
    FIRST_PERSON = 0, //!< プレイヤーの目線位置から表示します。
    THIRD_PERSON = 1 //!< プレイヤー後方からデバッグ表示します。
};

/**
 * @brief 一人称とデバッグ用三人称を切り替えられるプレイヤーカメラです。
 */
class SceneCamera final : public CameraBase
{
public:
    /**
     * @brief SceneCameraを生成します。
     */
    SceneCamera();

    /**
     * @brief SceneCameraを破棄します。
     */
    ~SceneCamera() override = default;

    /**
     * @brief 旋回角度、距離、注視点からカメラ位置と注視点を更新します。
     */
    void Update() override;

    /**
     * @brief カメラを水平方向と垂直方向へ旋回します。
     * @param[in] _yawDeltaDegrees 水平方向の旋回量です。
     * @param[in] _pitchDeltaDegrees 垂直方向の旋回量です。
     */
    void Rotate(float _yawDeltaDegrees, float _pitchDeltaDegrees);

    /**
     * @brief カメラと注視点の距離を変更します。
     * @param[in] _distanceDelta 距離へ加算する値です。
     */
    void Zoom(float _distanceDelta);

    /**
     * @brief 一人称と三人称の表示視点を切り替えます。
     * @return 切り替え後の表示視点です。
     */
    CAMERA_VIEW_MODE ToggleViewMode();

    /**
     * @brief カメラの表示視点を設定します。
     * @param[in] _viewMode 設定する表示視点です。
     */
    void SetViewMode(CAMERA_VIEW_MODE _viewMode);

    /**
     * @brief 現在のカメラ表示視点を取得します。
     * @return 現在の表示視点です。
     */
    CAMERA_VIEW_MODE GetViewMode() const;

    /**
     * @brief カメラの注視点を設定します。
     * @param[in] _target 新しい注視点です。
     */
    void SetTarget(const DirectX::XMFLOAT3& _target);

    /**
     * @brief カメラが追従する注視点の絶対座標を設定します。
     * @param[in] _target プレイヤー位置から算出したワールド座標系の注視点です。
     */
    void SetFollowTarget(const DirectX::XMFLOAT3& _target);

    /**
     * @brief カメラ注視点を追従先へ滑らかに近づけます。
     * @param[in] _deltaTime 前回描画フレームからの経過時間です。
     */
    void UpdateFollow(float _deltaTime);

    /**
     * @brief カメラの注視点をワールド座標系で平行移動します。
     * @param[in] _worldDelta 注視点へ加算するワールド座標系の移動量です。
     * @note 追従先も同時に動かすため、UpdateFollowで元の位置へ戻りません。
     *       エディタのようにPlayerへ追従しない場面での視点移動に使います。
     */
    void MoveTarget(const DirectX::XMFLOAT3& _worldDelta);

    /**
     * @brief カメラの水平方向の前方ベクトルを取得します。
     * @return 正規化済みの前方ベクトルを返します。
     */
    DirectX::XMFLOAT3 GetHorizontalForward() const;

    /**
     * @brief カメラの水平方向の右ベクトルを取得します。
     * @return 正規化済みの右ベクトルを返します。
     */
    DirectX::XMFLOAT3 GetHorizontalRight() const;

    /**
     * @brief カメラの水平方向の旋回角度を取得します。
     * @return Yaw角度を度数法で返します。
     */
    float GetYawDegrees() const;

    /**
     * @brief カメラの垂直方向の旋回角度を取得します。
     * @return Pitch角度を度数法で返します。
     */
    float GetPitchDegrees() const;

    /**
     * @brief 画面比率を設定します。
     * @param[in] _clientWidth クライアント領域の幅です。
     * @param[in] _clientHeight クライアント領域の高さです。
     */
    void SetAspect(int _clientWidth, int _clientHeight);

private:
    static constexpr float MIN_PITCH_DEGREES = -80.0f;
    static constexpr float MAX_PITCH_DEGREES = 80.0f;
    static constexpr float MIN_DISTANCE = 2.0f;
    static constexpr float MAX_DISTANCE = 40.0f;
    static constexpr float FOLLOW_SMOOTH_SPEED = 12.0f;

    DirectX::XMFLOAT3 m_target{ 0.0f, 1.0f, 0.0f }; //!< カメラの注視点です。
    DirectX::XMFLOAT3 m_targetDestination{ 0.0f, 1.0f, 0.0f }; //!< 滑らかに追従する目標注視点です。
    float m_yawDegrees = 0.0f; //!< 水平方向の旋回角度です。
    float m_pitchDegrees = 0.0f; //!< 垂直方向の旋回角度です。
    float m_distance = 14.0f; //!< 注視点からカメラまでの距離です。
    CAMERA_VIEW_MODE m_viewMode = CAMERA_VIEW_MODE::FIRST_PERSON; //!< 現在の表示視点です。
};
