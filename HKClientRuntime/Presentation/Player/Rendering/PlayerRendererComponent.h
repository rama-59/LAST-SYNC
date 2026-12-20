#pragma once

#include "11-Component/02-Renderer/RendererComponent.h"

/**
 * @brief GameObjectをプレイヤーとして描画するComponentです。
 * @note 立方体の本体に加え、前方(+Z)へ向きを示す突起を描画します。
 */
class PlayerRendererComponent final : public RendererComponent
{
public:
    /**
     * @brief プレイヤー本体と向きを示す突起を描画します。
     */
    void Draw() const override;
    /** @brief 代替モデルの本体と前方の突起を含むワールド境界を返します。 */
    bool TryGetWorldDrawBounds(DirectX::BoundingBox& out) const override;
    // 描画とカリングで同じ屈伸の割合を使います。
    void SetCrouchWeight(float weight) { m_crouchWeight = weight; }

private:
    float m_crouchWeight = 0.0f;
    /**
     * @brief 補間済み描画Transformを使って前方(+Z)の突起を描画します。
     */
    void DrawDirectionIndicator() const;
};
