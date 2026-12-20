#pragma once

#include <DirectXMath.h>

/**
 * @brief シーン全体のライティング設定です。
 */
struct SceneLighting
{
    DirectX::XMFLOAT3 m_direction{ 0.0f, 1.0f, -1.0f }; //!< 光源へ向かう向きです。
    DirectX::XMFLOAT3 m_color{ 1.0f, 1.0f, 1.0f }; //!< 平行光源の色です。
    float m_intensity = 1.0f; //!< 平行光源の強さです。
    DirectX::XMFLOAT3 m_ambientColor{ 1.0f, 1.0f, 1.0f }; //!< 環境光の色です。
    float m_ambientIntensity = 0.25f; //!< 環境光の強さです。
    float m_specularPower = 32.0f; //!< スペキュラの鋭さです。
    float m_specularIntensity = 0.3f; //!< スペキュラの強さです。
    bool m_isShadowEnabled = true; //!< 影を落とす場合はtrueです。
};
