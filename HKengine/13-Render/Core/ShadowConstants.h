#pragma once

#include <DirectXMath.h>

/**
 * @brief シャドウ適用シェーダーへ渡す定数です。
 * @note Data/Shaders/Shadow.hlsli の cbuffer Shadow と同じ並びにしてください。
 */
struct ShadowConstants
{
    DirectX::XMFLOAT4X4 m_view{}; //!< 転置済みライトビュー行列です。
    DirectX::XMFLOAT4X4 m_projection{}; //!< 転置済みライト射影行列です。
    //! xが定数バイアス、yが法線オフセット、zが解像度、wが有効フラグです。
    DirectX::XMFLOAT4 m_parameters{ 0.0015f, 0.02f, 2048.0f, 0.0f };
    //! xyzが環境光の色、wが環境光の強さです。影の中でもこの分は残します。
    DirectX::XMFLOAT4 m_ambient{ 1.0f, 1.0f, 1.0f, 0.25f };
};
