#ifndef __GEOMETORY_H__
#define __GEOMETORY_H__

#include <Windows.h>
#include <DirectXMath.h>
#include "Shader.h"
#include "MeshBuffer.h"
#include "ShadowConstants.h"
#include <memory>

class Geometory
{
public:
	static void Init();
	static void Uninit();
	/**
	 * @brief シェーダーライブラリの再読み込み結果を既定シェーダーへ反映します。
	 * @return 既定シェーダーの更新に成功した場合はtrueを返します。
	 */
	static bool ReloadShaders();

	static void SetWorld(DirectX::XMFLOAT4X4 _world);
	static void SetView(DirectX::XMFLOAT4X4 _view);
	static void SetProjection(DirectX::XMFLOAT4X4 _proj);
	static void SetColor(DirectX::XMFLOAT4 _color);
	static void SetLightDirection(DirectX::XMFLOAT3 _dir);
	static void EnableLight(bool _enable);
	/**
	 * @brief プリミティブへ影を落とすための定数を設定します。
	 * @param[in] _constants シャドウ適用へ渡す定数です。
	 */
	static void SetShadowData(const ShadowConstants& _constants);
	/**
	 * @brief プリミティブ描画へ使うシャドウマップを設定します。
	 * @param[in] _resource シャドウマップSRVです。nullptrなら解除します。
	 */
	static void SetShadowMap(ID3D11ShaderResourceView* _resource);

	static void AddLine(
		DirectX::XMFLOAT3 _startPos, DirectX::XMFLOAT4 _startColor,
		DirectX::XMFLOAT3 _endPos, DirectX::XMFLOAT4 _endColor);
	static void DrawLines();
	static void DrawBox();
	static void DrawSphere();
	static void DrawCylinder();
	static void DrawCone();
	/** @brief 半径1・高さ1の円筒側面を描きます。安置の壁へワールド行列と色を適用します。 */
	static void DrawRingWall();

private:
	/** @brief シャドウ定数とシャドウマップをピクセルシェーダーへ適用します。 */
	static void ApplyShadow();
	/** @brief 既定シェーダーへ現在の定数を書き込み、指定メッシュを描画します。 @param[in] _mesh 描画するメッシュです。 */
	static void DrawMesh(MeshBuffer& _mesh);
	static void MakeVertexShader();
	static void MakePixelShader();
	static void MakeLine();
	static void MakeBox();
	static void MakeSphere();
	static void MakeCylinder();
	static void MakeCone();
	/** @brief 上端へ透明になる円筒側面を、1回で描画できるメッシュとして作成します。 */
	static void MakeRingWall();

private:
	struct Vertex
	{
		DirectX::XMFLOAT3 m_pos;
		DirectX::XMFLOAT4 m_color;
		DirectX::XMFLOAT3 m_normal;
	};
	struct Data
	{
		static const int LineNum = 10000 * 2; // 1�����ɂ��A2���_
		std::shared_ptr<VertexShader> m_defVS;
		std::shared_ptr<PixelShader> m_defPS;
		DirectX::XMFLOAT4X4 m_matrix[3];
		DirectX::XMFLOAT4 m_param[2];
		ShadowConstants m_shadow;
		ID3D11ShaderResourceView* m_shadowMap;
		Vertex m_lineVtx[LineNum];
		UINT m_lineIndex;
		std::shared_ptr<MeshBuffer> m_lineMesh;
		std::shared_ptr<MeshBuffer> m_boxMesh;
		std::shared_ptr<MeshBuffer> m_sphereMesh;
		std::shared_ptr<MeshBuffer> m_cylinderMesh;
		std::shared_ptr<MeshBuffer> m_coneMesh;
		std::shared_ptr<MeshBuffer> m_ringWallMesh;
	};
	static Data m_data;
};

#endif // __GEOMETORY_H__

