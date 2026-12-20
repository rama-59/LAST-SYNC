#pragma once

#include "11-Component/01-Collider/Collider3DComponent.h"
#include "03-Math/Vector.h"

class CubeCollider3DComponent : public Collider3DComponent
{
public:
	/**
	 * @brief CubeCollider3DComponentを生成します。
	 */
    void SetHalfExtents(const Vector3& _halfExtents);
	/**
	* @brief CubeCollider3DComponentの半分のサイズを取得します。
	*/
    const Vector3& GetHalfExtents() const;

private:
    Vector3 m_halfExtents = Vector3{ 0.5f, 0.5f, 0.5f };
};
