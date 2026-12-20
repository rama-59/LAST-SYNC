#include "CylinderRendererComponent.h"

#include "13-Render/Core/Geometory.h"

// 円柱を描画します。
void CylinderRendererComponent::Draw() const
{
    if (ApplySelectionOutlineState())
    {
        Geometory::DrawCylinder();
        RestoreSelectionOutlineState();
    }

    if (!ApplyGeometoryState())
    {
        return;
    }
    Geometory::DrawCylinder();
}


