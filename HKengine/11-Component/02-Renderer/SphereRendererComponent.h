#pragma once

#include "RendererComponent.h"

/**
 * @brief GameObjectを球として描画するComponentです。
 */
class SphereRendererComponent final : public RendererComponent
{
public:
    /**
     * @brief SphereRendererComponentを生成します。
     */
    SphereRendererComponent() = default;

    /**
     * @brief SphereRendererComponentを破棄します。
     */
    ~SphereRendererComponent() override = default;

    /**
     * @brief 所有元GameObjectのTransformで球を描画します。
     */
    void Draw() const override;
};
