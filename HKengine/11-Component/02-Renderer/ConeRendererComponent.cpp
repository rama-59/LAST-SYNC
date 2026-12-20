#include "ConeRendererComponent.h"

#include "13-Render/Core/Geometory.h"

// 円錐を描画します。
void ConeRendererComponent::Draw() const
{
    if (ApplySelectionOutlineState())
    {
        Geometory::DrawCone();
        RestoreSelectionOutlineState();
    }

    if (!ApplyGeometoryState())
    {
        return;
    }
    Geometory::DrawCone();
}


