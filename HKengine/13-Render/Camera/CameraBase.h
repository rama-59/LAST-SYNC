#ifndef __CAMERA_BASE_H__
#define __CAMERA_BASE_H__

#include <DirectXMath.h>

class CameraBase
{
public:
	CameraBase();
	virtual ~CameraBase();

	virtual void Update() = 0;

	DirectX::XMFLOAT4X4 GetView(bool _transpose = true);
	DirectX::XMFLOAT4X4 GetProj(bool _transpose = true);

	DirectX::XMFLOAT3 GetPos();
	DirectX::XMFLOAT3 GetLook();

    /** @brief 描画用の近クリップ距離を返します。 */
    float GetNearPlane() const { return m_near; }
    /** @brief 描画用の遠クリップ距離を返します。 */
    float GetFarPlane() const { return m_far; }

protected:
	DirectX::XMFLOAT3 m_pos, m_look, m_up;
	float m_fovy, m_aspect, m_near, m_far;
};

#endif // __CAMERA_BASE_H__