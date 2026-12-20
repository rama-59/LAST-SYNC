#pragma once

#include <DirectXMath.h>

/**
 * @brief 現在フレームのビュー行列と射影行列を共有する名前空間です。
 * @note Geometory以外の描画（Model等）も同じカメラ行列を参照するために使います。
 *       いずれもシェーダーへそのまま渡せる転置済みの行列です。
 */
namespace RenderView
{
    /**
     * @brief 現在フレームのカメラ行列を設定します。
     * @param[in] _view 転置済みのビュー行列です。
     * @param[in] _projection 転置済みの射影行列です。
     */
    void SetMatrices(
        const DirectX::XMFLOAT4X4& _view,
        const DirectX::XMFLOAT4X4& _projection);

    /**
     * @brief 現在フレームのビュー行列を取得します。
     * @return 転置済みのビュー行列を返します。
     */
    const DirectX::XMFLOAT4X4& GetView();

    /**
     * @brief 現在フレームの射影行列を取得します。
     * @return 転置済みの射影行列を返します。
     */
    const DirectX::XMFLOAT4X4& GetProjection();
}
