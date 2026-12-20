#pragma once

#include "RendererComponent.h"

/**
 * @brief GameObjectを立方体として描画するComponentです。
 */
class BoxRendererComponent final : public RendererComponent
{
public:
    /**
     * @brief BoxRendererComponentを生成します。
     */
    BoxRendererComponent() = default;

    /**
     * @brief BoxRendererComponentを破棄します。
     */
    ~BoxRendererComponent() override = default;

    /**
     * @brief 所有元GameObjectのTransformで立方体を描画します。
     */
    void Draw() const override;
};
