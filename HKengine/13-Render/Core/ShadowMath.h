#pragma once

#include <DirectXMath.h>

namespace ShadowMath
{
    /**
     * @brief シャドウ描画へ渡すライト空間行列です。
     */
    struct Matrices
    {
        DirectX::XMFLOAT4X4 m_view{}; //!< 転置済みライトビュー行列です。
        DirectX::XMFLOAT4X4 m_projection{}; //!< 転置済みライト正射影行列です。
    };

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
        unsigned int _resolution);

    /**
     * @brief ライトビュー行列のXY移動を固定ワールド座標でシャドウテクセルへスナップします。
     * @param[in,out] _transposedView スナップ対象の転置済みビュー行列です。
     * @param[in] _stableWorldPoint テクセルへ固定するワールド座標です。
     * @param[in] _extent 正射影範囲の一辺です。
     * @param[in] _resolution シャドウマップの一辺の解像度です。
     */
    void SnapViewToTexel(
        DirectX::XMFLOAT4X4& _transposedView,
        const DirectX::XMFLOAT3& _stableWorldPoint,
        float _extent,
        unsigned int _resolution);
}
