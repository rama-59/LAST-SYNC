#pragma once

#include <DirectXMath.h>

#include "03-Math/Vector.h"

/**
 * @brief モデル固有の表示補正値をまとめたデータです。
 */
struct ModelPresentation
{
    Vector3 m_positionOffset{}; //!< モデルローカル空間の位置補正です。
    float m_yawOffsetDegrees = 0.0f; //!< モデルローカル空間のY軸回転補正です。
    float m_uniformScale = 1.0f; //!< モデル固有の一様表示倍率です。
    float m_heightScale = 1.0f; //!< 足元の補正を保ったまま高さだけに適用する描画倍率です。
};

namespace ModelPresentationMath
{
    /**
     * @brief モデル表示補正と基準倍率からローカル表示行列を作成します。
     * @param[in] _presentation モデル固有の表示補正値です。
     * @param[in] _scaleBase Model読み込み時の基準倍率です。
     * @return スケール、ヨー回転、位置補正を合成した行列です。
     */
    inline DirectX::XMMATRIX MakeMatrix(
        const ModelPresentation& _presentation,
        float _scaleBase = 1.0f)
    {
        float safeScaleBase = 1.0f;
        if (_scaleBase > 0.0f)
        {
            safeScaleBase = _scaleBase;
        }
        float safeUniformScale = 1.0f;
        if (_presentation.m_uniformScale > 0.0f)
        {
            safeUniformScale = _presentation.m_uniformScale;
        }
        const float scale = safeScaleBase * safeUniformScale;
        const float yawRadians = _presentation.m_yawOffsetDegrees * DirectX::XM_PI / 180.0f;
        return DirectX::XMMatrixScaling(scale, scale * _presentation.m_heightScale, scale)
            * DirectX::XMMatrixRotationY(yawRadians)
            * DirectX::XMMatrixTranslation(
                _presentation.m_positionOffset.x,
                _presentation.m_positionOffset.y,
                _presentation.m_positionOffset.z);
    }
}

namespace ModelAttachmentMath
{
    /**
     * @brief 本体基準倍率と表示倍率に対するアタッチメント補償値を求めます。
     * @param[in] _bodyScaleBase 本体Modelの読み込み基準倍率です。
     * @param[in] _bodyUniformScale 本体の表示一様倍率です。
     * @param[in] _isInheritingBodyScale 本体表示倍率を継承する場合はtrueです。
     * @return 本体基準倍率を常に打ち消し、表示倍率だけ必要に応じて打ち消す係数です。
     */
    inline float ResolveBodyScaleCompensation(
        float _bodyScaleBase,
        float _bodyUniformScale,
        bool _isInheritingBodyScale)
    {
        float safeScaleBase = 1.0f;
        if (_bodyScaleBase > 0.0f)
        {
            safeScaleBase = _bodyScaleBase;
        }
        float safeUniformScale = 1.0f;
        if (_bodyUniformScale > 0.0f)
        {
            safeUniformScale = _bodyUniformScale;
        }
        float uniformCompensation = 1.0f;
        // 継承しない場合だけ本体の表示倍率を打ち消します。
        if (!_isInheritingBodyScale)
        {
            uniformCompensation = 1.0f / safeUniformScale;
        }
        return (1.0f / safeScaleBase) * uniformCompensation;
    }

    /**
     * @brief ボーン追従モデルのローカル補正、ボーン姿勢、表示ワールド行列を合成します。
     * @param[in] _positionOffset ボーンローカルの位置補正です。
     * @param[in] _rotationEulerDegrees XYZ順のボーンローカル回転補正です。
     * @param[in] _uniformScale 付属モデルの一様倍率です。
     * @param[in] _globalPose 追従先ボーンのモデルローカル姿勢です。
     * @param[in] _scaledWorld 本体モデルの表示補正を含むワールド行列です。
     * @param[in] _bodyScaleCompensation 本体スケールを打ち消す係数です。1.0で本体スケールを継承します。
     * @return 付属モデルへ渡すワールド行列です。
     */
    inline DirectX::XMMATRIX MakeMatrix(
        const Vector3& _positionOffset,
        const Vector3& _rotationEulerDegrees,
        float _uniformScale,
        const DirectX::SimpleMath::Matrix& _globalPose,
        const DirectX::XMMATRIX& _scaledWorld,
        float _bodyScaleCompensation = 1.0f)
    {
        const float degreesToRadians = DirectX::XM_PI / 180.0f;
        float safeCompensation = 1.0f;
        if (_bodyScaleCompensation > 0.0f)
        {
            safeCompensation = _bodyScaleCompensation;
        }
        float safeUniformScale = 1.0f;
        if (_uniformScale > 0.0f)
        {
            safeUniformScale = _uniformScale;
        }
        const float appliedScale = safeUniformScale * safeCompensation;
        const Vector3 appliedPosition{
            _positionOffset.x * safeCompensation,
            _positionOffset.y * safeCompensation,
            _positionOffset.z * safeCompensation};
        const DirectX::XMMATRIX offset =
            DirectX::XMMatrixScaling(appliedScale, appliedScale, appliedScale)
            * DirectX::XMMatrixRotationRollPitchYaw(
                _rotationEulerDegrees.x * degreesToRadians,
                _rotationEulerDegrees.y * degreesToRadians,
                _rotationEulerDegrees.z * degreesToRadians)
            * DirectX::XMMatrixTranslation(
                appliedPosition.x,
                appliedPosition.y,
                appliedPosition.z);
        return offset
            * DirectX::XMLoadFloat4x4(&_globalPose)
            * _scaledWorld;
    }
}
