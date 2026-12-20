#include "SphereRendererComponent.h"

#include "13-Render/Core/Geometory.h"

// 球を描画する関数
void SphereRendererComponent::Draw() const
{
    if (ApplySelectionOutlineState())
    {
        Geometory::DrawSphere();
        RestoreSelectionOutlineState();
    }

    if (!ApplyGeometoryState())
    {
        return;
    }

    Geometory::DrawSphere();
}
