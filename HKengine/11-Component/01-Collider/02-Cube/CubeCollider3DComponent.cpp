#include "CubeCollider3DComponent.h"

void CubeCollider3DComponent::SetHalfExtents(const Vector3& _halfExtents)
{
    m_halfExtents = _halfExtents;
}

const Vector3& CubeCollider3DComponent::GetHalfExtents() const
{
    return m_halfExtents;
}
