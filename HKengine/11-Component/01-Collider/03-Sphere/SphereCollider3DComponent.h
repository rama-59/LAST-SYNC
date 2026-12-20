#pragma once

#include "11-Component/01-Collider/Collider3DComponent.h"

class SphereCollider3DComponent : public Collider3DComponent
{
public:
    void SetRadius(float _radius);
    float GetRadius() const;

private:
    float m_radius = 0.5f;
};
