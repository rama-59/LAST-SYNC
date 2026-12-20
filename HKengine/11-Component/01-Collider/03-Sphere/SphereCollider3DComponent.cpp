#include "SphereCollider3DComponent.h"

void SphereCollider3DComponent::SetRadius(float _radius)
{
    m_radius = _radius;
}

float SphereCollider3DComponent::GetRadius() const
{
    return m_radius;
}
