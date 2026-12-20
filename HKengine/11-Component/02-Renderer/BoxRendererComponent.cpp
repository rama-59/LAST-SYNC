#include "BoxRendererComponent.h"

#include "13-Render/Core/Geometory.h"

// 立方体を描画する関数
void BoxRendererComponent::Draw() const
{
    if (!ApplyGeometoryState())
    {
        return;
    }

    Geometory::DrawBox();
    DrawSelectionBoxOutline();
}
