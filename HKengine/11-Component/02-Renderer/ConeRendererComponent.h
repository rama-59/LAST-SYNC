#pragma once

#include "RendererComponent.h"

/**
 * @brief GameObjectを円錐として描画するComponentです。
 */
class ConeRendererComponent final : public RendererComponent
{
public:
    /**
     * @brief 円錐を描画します。
     */
    void Draw() const override;
};


