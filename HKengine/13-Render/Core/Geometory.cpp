#include "Geometory.h"

Geometory::Data Geometory::m_data;

#include "10-Resource/ShaderLibrary.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>


void Geometory::Init()
{
	for (int i = 0; i < 3; ++i)
	{
		DirectX::XMStoreFloat4x4(&m_data.m_matrix[i], DirectX::XMMatrixIdentity());
	}
	m_data.m_param[0] = DirectX::XMFLOAT4(1, 1, 1, 1);
	m_data.m_param[1] = DirectX::XMFLOAT4(1, 1, 1, 1);

	MakeVertexShader();
	MakePixelShader();
	MakeLine();
	MakeBox();
	MakeSphere();
	MakeCylinder();
	MakeCone();
	MakeRingWall();
}
void Geometory::Uninit()
{
	m_data.m_ringWallMesh.reset();
	m_data.m_coneMesh.reset();
	m_data.m_cylinderMesh.reset();
	m_data.m_sphereMesh.reset();
	m_data.m_boxMesh.reset();
	m_data.m_lineMesh.reset();
	m_data.m_defPS.reset();
	m_data.m_defVS.reset();
}

// シェーダーライブラリの再読み込み結果を既定シェーダーへ反映する関数
bool Geometory::ReloadShaders()
{
	const std::shared_ptr<VertexShader> newVertexShader = std::static_pointer_cast<VertexShader>(
		ShaderLibrary::Load("VS/VS_Geometory", SHADER_STAGE::VERTEX));
	const std::shared_ptr<PixelShader> newPixelShader = std::static_pointer_cast<PixelShader>(
		ShaderLibrary::Load("PS/PS_Geometory", SHADER_STAGE::PIXEL));
	if (!newVertexShader || !newPixelShader)
	{
		return false;
	}

	m_data.m_defVS = newVertexShader;
	m_data.m_defPS = newPixelShader;
	return true;
}

void Geometory::SetWorld(DirectX::XMFLOAT4X4 _world)
{
	m_data.m_matrix[0] = _world;
}
void Geometory::SetView(DirectX::XMFLOAT4X4 _view)
{
	m_data.m_matrix[1] = _view;
}
void Geometory::SetProjection(DirectX::XMFLOAT4X4 _proj)
{
	m_data.m_matrix[2] = _proj;
}
void Geometory::SetColor(DirectX::XMFLOAT4 _color)
{
	m_data.m_param[0] = _color;
}
void Geometory::SetLightDirection(DirectX::XMFLOAT3 _dir)
{
	DirectX::XMVECTOR vDir = DirectX::XMLoadFloat3(&_dir);
	DirectX::XMStoreFloat3(&_dir, DirectX::XMVector3Normalize(vDir));
	m_data.m_param[1].x = _dir.x;
	m_data.m_param[1].y = _dir.y;
	m_data.m_param[1].z = _dir.z;
}
void Geometory::EnableLight(bool _enable)
{
	// シェーダーへ渡す値は、ライティング無効時に1になります。
	if (_enable)
	{
		m_data.m_param[1].w = 0.0f;
	}
	else
	{
		m_data.m_param[1].w = 1.0f;
	}
}

// プリミティブへ影を落とすための定数を設定する関数
void Geometory::SetShadowData(const ShadowConstants& _constants)
{
	m_data.m_shadow = _constants;
}

// プリミティブ描画へ使うシャドウマップを設定する関数
void Geometory::SetShadowMap(ID3D11ShaderResourceView* _resource)
{
	m_data.m_shadowMap = _resource;
}

// シャドウ用の定数とシャドウマップをピクセルシェーダーへ適用する関数
void Geometory::ApplyShadow()
{
	if (!m_data.m_defPS)
	{
		return;
	}
	m_data.m_defPS->WriteBuffer(4, &m_data.m_shadow);
	m_data.m_defPS->SetShaderResource(2, m_data.m_shadowMap);
}

void Geometory::AddLine(
	DirectX::XMFLOAT3 _startPos, DirectX::XMFLOAT4 _startColor,
	DirectX::XMFLOAT3 _endPos, DirectX::XMFLOAT4 _endColor)
{
	if (m_data.m_lineIndex < Data::LineNum)
	{
		m_data.m_lineVtx[m_data.m_lineIndex].m_pos = _startPos;
		m_data.m_lineVtx[m_data.m_lineIndex].m_color = _startColor;
		++m_data.m_lineIndex;
		m_data.m_lineVtx[m_data.m_lineIndex].m_pos = _endPos;
		m_data.m_lineVtx[m_data.m_lineIndex].m_color = _endColor;
		++m_data.m_lineIndex;
	}
}
void Geometory::DrawLines()
{
	DirectX::XMFLOAT4X4 worldBackup = m_data.m_matrix[0];
	DirectX::XMFLOAT4 colorBackup = m_data.m_param[0];
	float lightBackup = m_data.m_param[1].w;

	DirectX::XMStoreFloat4x4(&m_data.m_matrix[0], DirectX::XMMatrixIdentity());
	m_data.m_param[0] = DirectX::XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f);
	m_data.m_param[1].w = 1.0f;
	
	m_data.m_defVS->WriteBuffer(0, m_data.m_matrix);
	m_data.m_defVS->WriteBuffer(1, m_data.m_param);
	m_data.m_defVS->Bind();
	ApplyShadow();
	m_data.m_defPS->Bind();
	m_data.m_lineMesh->Write(m_data.m_lineVtx);
	m_data.m_lineMesh->Draw(m_data.m_lineIndex);
	
	m_data.m_matrix[0] = worldBackup;
	m_data.m_param[0] = colorBackup;
	m_data.m_param[1].w = lightBackup;

	m_data.m_lineIndex = 0;
}
void Geometory::DrawBox()
{
	DrawMesh(*m_data.m_boxMesh);
}

void Geometory::DrawSphere()
{
	DrawMesh(*m_data.m_sphereMesh);
}

// 円柱を描画します。
void Geometory::DrawCylinder()
{
	DrawMesh(*m_data.m_cylinderMesh);
}

// 円錐を描画します。
void Geometory::DrawCone()
{
	DrawMesh(*m_data.m_coneMesh);
}

// 単位円筒の側面を、現在のワールド行列と色で一括描画します。
void Geometory::DrawRingWall()
{
	DrawMesh(*m_data.m_ringWallMesh);
}

// 安置の壁を1回で描画するため、下端から上端へ透明になる三角形リストを作成します。
void Geometory::MakeRingWall()
{
	constexpr int segments = 128;
	std::array<Vertex, segments * 6> vertices{};
	for (int i = 0; i < segments; ++i)
	{
		const float a = 2.0f * std::numbers::pi_v<float> * i / segments;
		const float b = 2.0f * std::numbers::pi_v<float> * (i + 1) / segments;
		const Vertex lowA{{std::cos(a), 0, std::sin(a)}, {1, 1, 1, .30f}, {0, 1, 0}};
		const Vertex lowB{{std::cos(b), 0, std::sin(b)}, {1, 1, 1, .30f}, {0, 1, 0}};
		const Vertex highA{{std::cos(a), 1, std::sin(a)}, {1, 1, 1, .06f}, {0, 1, 0}};
		const Vertex highB{{std::cos(b), 1, std::sin(b)}, {1, 1, 1, .06f}, {0, 1, 0}};
		const std::array<Vertex, 6> quad{lowA, highA, lowB, lowB, highA, highB};
		std::copy(quad.begin(), quad.end(), vertices.begin() + i * 6);
	}
	MeshBuffer::Description desc{};
	desc.m_pVtx = vertices.data();
	desc.m_vtxSize = sizeof(Vertex);
	desc.m_vtxCount = static_cast<UINT>(vertices.size());
	desc.m_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	m_data.m_ringWallMesh = std::make_shared<MeshBuffer>(desc);
}

// 現在の行列・色・影設定で既定シェーダーを適用し、メッシュを描画する関数
void Geometory::DrawMesh(MeshBuffer& _mesh)
{
	m_data.m_defVS->WriteBuffer(0, m_data.m_matrix);
	m_data.m_defVS->WriteBuffer(1, m_data.m_param);
	m_data.m_defVS->Bind();
	ApplyShadow();
	m_data.m_defPS->Bind();
	_mesh.Draw();
}

void Geometory::MakeVertexShader()
{
	m_data.m_defVS = std::static_pointer_cast<VertexShader>(
		ShaderLibrary::Load("VS/VS_Geometory", SHADER_STAGE::VERTEX));
}

void Geometory::MakePixelShader()
{
	m_data.m_defPS = std::static_pointer_cast<PixelShader>(
		ShaderLibrary::Load("PS/PS_Geometory", SHADER_STAGE::PIXEL));
}

void Geometory::MakeLine()
{
	MeshBuffer::Description desc = {};
	for (int i = 0; i < Data::LineNum; ++i)
	{
		m_data.m_lineVtx[i].m_pos = DirectX::XMFLOAT3(0.0f, 0.0f, 0.0f);
		m_data.m_lineVtx[i].m_color = DirectX::XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f);
		m_data.m_lineVtx[i].m_normal = DirectX::XMFLOAT3(0.0f, 1.0f, 0.0f);
	}
	desc.m_pVtx = m_data.m_lineVtx;
	desc.m_vtxSize = sizeof(Vertex);
	desc.m_vtxCount = Data::LineNum;
	desc.m_isWrite = true;
	desc.m_topology = D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
	m_data.m_lineIndex = 0;
	m_data.m_lineMesh = std::make_shared<MeshBuffer>(desc);
}
void Geometory::MakeBox()
{
	const float d = 0.5f;
	DirectX::XMFLOAT4 color(1.0f, 1.0f, 1.0f, 1.0f);
	DirectX::XMFLOAT3 normal[] = {
		DirectX::XMFLOAT3( 1.0f, 0.0f, 0.0f),
		DirectX::XMFLOAT3(-1.0f, 0.0f, 0.0f),
		DirectX::XMFLOAT3( 0.0f, 1.0f, 0.0f),
		DirectX::XMFLOAT3( 0.0f,-1.0f, 0.0f),
		DirectX::XMFLOAT3( 0.0f, 0.0f, 1.0f),
		DirectX::XMFLOAT3( 0.0f, 0.0f,-1.0f),
	};
	Vertex vtx[] = {
		// +X
		{DirectX::XMFLOAT3( d, d,-d), color, normal[0]},
		{DirectX::XMFLOAT3( d, d, d), color, normal[0]},
		{DirectX::XMFLOAT3( d,-d,-d), color, normal[0]},
		{DirectX::XMFLOAT3( d,-d, d), color, normal[0]},
		// -X
		{DirectX::XMFLOAT3(-d, d, d), color, normal[1]},
		{DirectX::XMFLOAT3(-d, d,-d), color, normal[1]},
		{DirectX::XMFLOAT3(-d,-d, d), color, normal[1]},
		{DirectX::XMFLOAT3(-d,-d,-d), color, normal[1]},
		// +Y
		{DirectX::XMFLOAT3(-d, d, d), color, normal[2]},
		{DirectX::XMFLOAT3( d, d, d), color, normal[2]},
		{DirectX::XMFLOAT3(-d, d,-d), color, normal[2]},
		{DirectX::XMFLOAT3( d, d,-d), color, normal[2]},
		// -Y
		{DirectX::XMFLOAT3(-d,-d,-d), color, normal[3]},
		{DirectX::XMFLOAT3( d,-d,-d), color, normal[3]},
		{DirectX::XMFLOAT3(-d,-d, d), color, normal[3]},
		{DirectX::XMFLOAT3( d,-d, d), color, normal[3]},
		// +Z
		{DirectX::XMFLOAT3(-d, d, d), color, normal[4]},
		{DirectX::XMFLOAT3( d, d, d), color, normal[4]},
		{DirectX::XMFLOAT3(-d,-d, d), color, normal[4]},
		{DirectX::XMFLOAT3( d,-d, d), color, normal[4]},
		// -Z
		{DirectX::XMFLOAT3(-d,-d,-d), color, normal[5]},
		{DirectX::XMFLOAT3( d,-d,-d), color, normal[5]},
		{DirectX::XMFLOAT3(-d, d,-d), color, normal[5]},
		{DirectX::XMFLOAT3( d, d,-d), color, normal[5]},
	};
	WORD idx[] = {
		 2, 0, 1,  1, 3, 2,
		 6, 4, 5,  5, 7, 6,
		10, 8, 9,  9,11,10,
		14,12,13, 13,15,14,
		18,16,17, 17,19,18,
		22,20,21, 21,23,22,
	};
	MeshBuffer::Description desc = {};
	desc.m_pVtx = vtx;
	desc.m_vtxSize = sizeof(Vertex);
	desc.m_vtxCount = _countof(vtx);
	desc.m_pIdx = idx;
	desc.m_idxSize = sizeof(idx[0]);
	desc.m_idxCount = _countof(idx);
	desc.m_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	m_data.m_boxMesh = std::make_shared<MeshBuffer>(desc);
}
void Geometory::MakeSphere()
{
	std::vector<Vertex> vtx;
	const int detail = 32;
	for (int j = 0; j < detail / 2 + 1; ++j)
	{
		float radY = DirectX::XM_2PI / detail * j;
		for (int i = 0; i < detail; ++i)
		{
			float radXZ = DirectX::XM_2PI / detail * i;
			float x = sinf(radY) * sinf(radXZ);
			float y = cosf(radY);
			float z = sinf(radY) * cosf(radXZ);
			vtx.push_back({
				DirectX::XMFLOAT3(x * 0.5f, y * 0.5f, z * 0.5f),
				DirectX::XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f),
				DirectX::XMFLOAT3(x, y, z)
			});
		}
	}
	std::vector<DWORD> idx;
	for (int j = 0; j < detail / 2; ++j)
	{
		for (int i = 0; i < detail; ++i)
		{
			idx.push_back((j + 1) * detail + i);
			idx.push_back(j * detail + i);
			idx.push_back(j * detail + ((i + 1) % detail));
			idx.push_back(idx.back());
			idx.push_back((j + 1) * detail + ((i + 1) % detail));
			idx.push_back((j + 1) * detail + i);
		}
	}
	MeshBuffer::Description desc = {};
	desc.m_pVtx = vtx.data();
	desc.m_vtxSize = sizeof(Vertex);
	desc.m_vtxCount = static_cast<UINT>(vtx.size());
	desc.m_pIdx = idx.data();
	desc.m_idxSize = sizeof(idx[0]);
	desc.m_idxCount = static_cast<UINT>(idx.size());
	desc.m_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	m_data.m_sphereMesh = std::make_shared<MeshBuffer>(desc);
}

// 単位サイズの円柱メッシュを作成します。
void Geometory::MakeCylinder()
{
	constexpr int DETAIL = 32;
	constexpr float RADIUS = 0.5f;
	constexpr float HALF_HEIGHT = 0.5f;
	const DirectX::XMFLOAT4 color(1.0f, 1.0f, 1.0f, 1.0f);
	std::vector<Vertex> vertices;
	std::vector<DWORD> indices;

	for (int index = 0; index < DETAIL; ++index)
	{
		const float angle = DirectX::XM_2PI * static_cast<float>(index) / DETAIL;
		const float x = sinf(angle);
		const float z = cosf(angle);
		vertices.push_back({ { x * RADIUS, -HALF_HEIGHT, z * RADIUS }, color, { x, 0.0f, z } });
		vertices.push_back({ { x * RADIUS, HALF_HEIGHT, z * RADIUS }, color, { x, 0.0f, z } });
	}

	for (int index = 0; index < DETAIL; ++index)
	{
		const DWORD next = static_cast<DWORD>((index + 1) % DETAIL);
		const DWORD bottom = static_cast<DWORD>(index * 2);
		const DWORD top = bottom + 1;
		const DWORD nextBottom = next * 2;
		const DWORD nextTop = nextBottom + 1;
		indices.insert(indices.end(), { bottom, top, nextTop, nextTop, nextBottom, bottom });
	}

	const DWORD bottomCenter = static_cast<DWORD>(vertices.size());
	vertices.push_back({ { 0.0f, -HALF_HEIGHT, 0.0f }, color, { 0.0f, -1.0f, 0.0f } });
	const DWORD topCenter = static_cast<DWORD>(vertices.size());
	vertices.push_back({ { 0.0f, HALF_HEIGHT, 0.0f }, color, { 0.0f, 1.0f, 0.0f } });
	for (int index = 0; index < DETAIL; ++index)
	{
		const DWORD next = static_cast<DWORD>((index + 1) % DETAIL);
		indices.insert(indices.end(), {
			bottomCenter, next * 2, static_cast<DWORD>(index * 2),
			topCenter, static_cast<DWORD>(index * 2 + 1), next * 2 + 1 });
	}

	MeshBuffer::Description description{};
	description.m_pVtx = vertices.data();
	description.m_vtxSize = sizeof(Vertex);
	description.m_vtxCount = static_cast<UINT>(vertices.size());
	description.m_pIdx = indices.data();
	description.m_idxSize = sizeof(DWORD);
	description.m_idxCount = static_cast<UINT>(indices.size());
	description.m_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	m_data.m_cylinderMesh = std::make_shared<MeshBuffer>(description);
}

// 単位サイズの円錐メッシュを作成します。
void Geometory::MakeCone()
{
	constexpr int DETAIL = 32;
	constexpr float RADIUS = 0.5f;
	constexpr float HALF_HEIGHT = 0.5f;
	const DirectX::XMFLOAT4 color(1.0f, 1.0f, 1.0f, 1.0f);
	std::vector<Vertex> vertices;
	std::vector<DWORD> indices;

	for (int index = 0; index < DETAIL; ++index)
	{
		const float angle = DirectX::XM_2PI * static_cast<float>(index) / DETAIL;
		const float x = sinf(angle);
		const float z = cosf(angle);
		const float normalScale = 1.0f / sqrtf(1.25f);
		const DirectX::XMFLOAT3 normal(x * normalScale, 0.5f * normalScale, z * normalScale);
		vertices.push_back({ { x * RADIUS, -HALF_HEIGHT, z * RADIUS }, color, normal });
		vertices.push_back({ { 0.0f, HALF_HEIGHT, 0.0f }, color, normal });
	}

	for (int index = 0; index < DETAIL; ++index)
	{
		const DWORD next = static_cast<DWORD>((index + 1) % DETAIL);
		indices.insert(indices.end(), {
			static_cast<DWORD>(index * 2), static_cast<DWORD>(index * 2 + 1), next * 2 });
	}

	const DWORD bottomCenter = static_cast<DWORD>(vertices.size());
	vertices.push_back({ { 0.0f, -HALF_HEIGHT, 0.0f }, color, { 0.0f, -1.0f, 0.0f } });
	for (int index = 0; index < DETAIL; ++index)
	{
		const DWORD next = static_cast<DWORD>((index + 1) % DETAIL);
		indices.insert(indices.end(), { bottomCenter, next * 2, static_cast<DWORD>(index * 2) });
	}

	MeshBuffer::Description description{};
	description.m_pVtx = vertices.data();
	description.m_vtxSize = sizeof(Vertex);
	description.m_vtxCount = static_cast<UINT>(vertices.size());
	description.m_pIdx = indices.data();
	description.m_idxSize = sizeof(DWORD);
	description.m_idxCount = static_cast<UINT>(indices.size());
	description.m_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	m_data.m_coneMesh = std::make_shared<MeshBuffer>(description);
}

