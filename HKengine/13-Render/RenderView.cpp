#include "RenderView.h"

namespace
{
    DirectX::XMFLOAT4X4 g_view = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    }; //!< 現在フレームの転置済みビュー行列です。

    DirectX::XMFLOAT4X4 g_projection = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    }; //!< 現在フレームの転置済み射影行列です。
}

// カメラ行列を設定する関数
void RenderView::SetMatrices(
    const DirectX::XMFLOAT4X4& _view,
    const DirectX::XMFLOAT4X4& _projection)
{
    g_view = _view;
    g_projection = _projection;
}

// ビュー行列を取得する関数
const DirectX::XMFLOAT4X4& RenderView::GetView()
{
    return g_view;
}

// 射影行列を取得する関数
const DirectX::XMFLOAT4X4& RenderView::GetProjection()
{
    return g_projection;
}
