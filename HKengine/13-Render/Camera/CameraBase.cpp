#include "CameraBase.h"

CameraBase::CameraBase()
	: m_pos(0.0f, 0.0f, -10.0f), m_look(0.0f, 0.0f, 0.0f), m_up(0.0f, 1.0f, 0.0f)
	, m_fovy(DirectX::XMConvertToRadians(60.0f)), m_aspect(16.0f / 9.0f), m_near(0.2f), m_far(1000.0f)
{
}
CameraBase::~CameraBase()
{
}

DirectX::XMFLOAT4X4 CameraBase::GetView(bool _transpose)
{
	DirectX::XMMATRIX mat = DirectX::XMMatrixLookAtLH(
		DirectX::XMLoadFloat3(&m_pos), DirectX::XMLoadFloat3(&m_look), DirectX::XMLoadFloat3(&m_up)
	);
	if (_transpose)
	{
		mat = DirectX::XMMatrixTranspose(mat);
	}
	DirectX::XMFLOAT4X4 fmat;
	DirectX::XMStoreFloat4x4(&fmat, mat);
	return fmat;
}

DirectX::XMFLOAT4X4 CameraBase::GetProj(bool _transpose)
{
	DirectX::XMMATRIX mat = DirectX::XMMatrixPerspectiveFovLH(m_fovy, m_aspect, m_near, m_far);
	if (_transpose)
	{
		mat = DirectX::XMMatrixTranspose(mat);
	}
	DirectX::XMFLOAT4X4 fmat;
	DirectX::XMStoreFloat4x4(&fmat, mat);
	return fmat;
}

DirectX::XMFLOAT3 CameraBase::GetPos()
{
	return m_pos;
}
DirectX::XMFLOAT3 CameraBase::GetLook()
{
	return m_look;
}
