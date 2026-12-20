#pragma once

#include "RendererComponent.h"

/**
 * @brief GameObjectを円柱として描画するComponentです。
 */
class CylinderRendererComponent final : public RendererComponent
{
public:
    /**
     * @brief 円柱を描画します。
     */
    void Draw() const override;
};


