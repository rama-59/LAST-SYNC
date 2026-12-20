#include "ShadowMath.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr float DEFAULT_EXTENT = 60.0f;
    constexpr float DEFAULT_NEAR_PLANE = 0.1f;

    /**
     * @brief 有効な正射影範囲を取得します。
     * @param[in] _extent 入力された範囲です。
     * @return 0より大きい範囲です。
     */
    float SanitizeExtent(float _extent)
    {
        if (std::isfinite(_extent) && _extent > 0.0f)
        {
            return _extent;
        }
        return DEFAULT_EXTENT;
    }

    /**
     * @brief 有効なシャドウ解像度を取得します。
     * @param[in] _resolution 入力された解像度です。
     * @return 1以上の解像度です。
     */
    unsigned int SanitizeResolution(unsigned int _resolution)
    {
        return (std::max)(_resolution, 1U);
    }

    /**
     * @brief 転置済み行列を非転置行列へ戻します。
     * @param[in] _transposedMatrix 転置済み行列です。
     * @return DirectXMathの計算用行列です。
     */
    DirectX::XMMATRIX LoadUntransposed(const DirectX::XMFLOAT4X4& _transposedMatrix)
    {
        return DirectX::XMMatrixTranspose(DirectX::XMLoadFloat4x4(&_transposedMatrix));
    }

    /**
     * @brief 計算用行列を転置して保存します。
     * @param[out] _transposedMatrix 保存先です。
     * @param[in] _matrix 計算用行列です。
     */
    void StoreTransposed(DirectX::XMFLOAT4X4& _transposedMatrix, const DirectX::XMMATRIX& _matrix)
    {
        DirectX::XMStoreFloat4x4(&_transposedMatrix, DirectX::XMMatrixTranspose(_matrix));
    }
}

namespace ShadowMath
{
    /**
     * @brief 注視点を覆うライト空間行列を生成します。
     * @param[in] _focusPoint シャドウ範囲の中心です。
     * @param[in] _lightDirection 注視点から光源へ向かう方向です。
     * @param[in] _extent 正射影範囲の一辺です。
     * @param[in] _resolution シャドウマップの一辺の解像度です。
     * @return 転置済みライトビュー・正射影行列です。
     */
    Matrices BuildMatrices(
        const DirectX::XMFLOAT3& _focusPoint,
        const DirectX::XMFLOAT3& _lightDirection,
        float _extent,
        unsigned int _resolution)
    {
        const float safeExtent = SanitizeExtent(_extent);
        DirectX::XMVECTOR focus = DirectX::XMLoadFloat3(&_focusPoint);
        DirectX::XMVECTOR direction = DirectX::XMLoadFloat3(&_lightDirection);
        if (DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(direction)) <= 0.000001f)
        {
            direction = DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        }
        direction = DirectX::XMVector3Normalize(direction);

        // lightDirectionは注視点から光源へ向かうため、光源側へ進んだ位置がカメラ位置です。
        const DirectX::XMVECTOR lightPosition = DirectX::XMVectorScale(direction, safeExtent);
        const DirectX::XMVECTOR worldUp = DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        const DirectX::XMVECTOR fallbackUp = DirectX::XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
        DirectX::XMVECTOR up = worldUp;
        // 光の向きと上方向がほぼ平行なら、ビューの基底を作れる別の軸を使います。
        if (std::abs(DirectX::XMVectorGetX(
            DirectX::XMVector3Dot(direction, worldUp))) > 0.95f)
        {
            up = fallbackUp;
        }

        // 注視点を含むLookAt計算は平行移動ごとに基底の丸め誤差を生むため、
        // 原点を向く固定基底へ注視点の平行移動だけを合成します。
        const DirectX::XMMATRIX lightBasisView = DirectX::XMMatrixLookAtLH(
            lightPosition,
            DirectX::XMVectorZero(),
            up);
        const DirectX::XMMATRIX view = DirectX::XMMatrixMultiply(
            DirectX::XMMatrixTranslationFromVector(DirectX::XMVectorNegate(focus)),
            lightBasisView);
        const DirectX::XMMATRIX projection = DirectX::XMMatrixOrthographicLH(
            safeExtent,
            safeExtent,
            DEFAULT_NEAR_PLANE,
            safeExtent * 2.0f);

        Matrices matrices;
        StoreTransposed(matrices.m_view, view);
        StoreTransposed(matrices.m_projection, projection);
        // カメラ追従する注視点ではなく、固定されたワールド原点を量子化基準にします。
        SnapViewToTexel(
            matrices.m_view,
            DirectX::XMFLOAT3{ 0.0f, 0.0f, 0.0f },
            safeExtent,
            _resolution);
        return matrices;
    }

    /**
     * @brief 固定ワールド座標がテクセル境界に重なるようライトビューを移動します。
     * @param[in,out] _transposedView スナップ対象の転置済みビュー行列です。
     * @param[in] _stableWorldPoint テクセルへ固定するワールド座標です。
     * @param[in] _extent 正射影範囲の一辺です。
     * @param[in] _resolution シャドウマップの一辺の解像度です。
     */
    void SnapViewToTexel(
        DirectX::XMFLOAT4X4& _transposedView,
        const DirectX::XMFLOAT3& _stableWorldPoint,
        float _extent,
        unsigned int _resolution)
    {
        const float safeExtent = SanitizeExtent(_extent);
        const unsigned int safeResolution = SanitizeResolution(_resolution);
        const float texelSize = safeExtent / static_cast<float>(safeResolution);
        DirectX::XMMATRIX view = LoadUntransposed(_transposedView);
        const DirectX::XMVECTOR stablePointInLightSpace = DirectX::XMVector3TransformCoord(
            DirectX::XMLoadFloat3(&_stableWorldPoint),
            view);
        const float snappedX = std::round(DirectX::XMVectorGetX(stablePointInLightSpace) / texelSize)
            * texelSize;
        const float snappedY = std::round(DirectX::XMVectorGetY(stablePointInLightSpace) / texelSize)
            * texelSize;
        view.r[3] = DirectX::XMVectorAdd(
            view.r[3],
            DirectX::XMVectorSet(
                snappedX - DirectX::XMVectorGetX(stablePointInLightSpace),
                snappedY - DirectX::XMVectorGetY(stablePointInLightSpace),
                0.0f,
                0.0f));
        StoreTransposed(_transposedView, view);
    }
}
