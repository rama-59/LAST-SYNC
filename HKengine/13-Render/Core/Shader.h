#ifndef __SHADER_H__
#define __SHADER_H__

#include "DirectX.h"
#include "Texture.h"
#include <string>
#include <map>
#include <vector>

struct ID3DInclude;

// シェーダーの基本クラス
class Shader
{
protected:
	enum KIND
	{
		VERTEX,
		PIXEL,
	};
protected:
	Shader(KIND _kind);
public:
	virtual ~Shader();
public:
	/**
	 * @brief インクルード解決器を指定して文字列からシェーダをコンパイルします。
	 * @param[in] _pCode コンパイルするHLSL文字列です。
	 * @param[in] _pInclude インクルード解決器です。不要ならnullptrです。
	 * @param[out] _errorMessage コンパイルエラー文字列の出力先です。不要ならnullptrです。
	 * @return コンパイル結果を示すHRESULTです。
	 */
	HRESULT Compile(
		const char* _pCode,
		ID3DInclude* _pInclude,
		std::string* _errorMessage = nullptr);


	// 定数の書き込み
	void WriteBuffer(UINT _slot, void* _pData);
	// テクスチャの設定
	void SetTexture(UINT _slot, Texture* _tex);
	/**
	 * @brief 生のシェーダーリソースを指定スロットへ設定します。
	 * @param[in] _slot シェーダーリソーススロットです。
	 * @param[in] _resource 設定するSRVです。nullptrなら解除します。
	 */
	void SetShaderResource(UINT _slot, ID3D11ShaderResourceView* _resource);
	// シェーダーを描画に使用
	virtual void Bind(void) = 0;

private:
	HRESULT Make(void* _pData, UINT _size);
protected:
	// シェーダーファイルを読み込んだ後、シェーダーの種類別に処理を行う
	virtual HRESULT MakeShader(void* _pData, UINT _size) = 0;

private:
	KIND m_kind;
protected:
	std::vector<ID3D11Buffer*> m_pBuffers;
	std::vector<ID3D11ShaderResourceView*> m_pTextures;
};

//----------
// 頂点シェーダ
class VertexShader : public Shader
{
public:
	VertexShader();
	~VertexShader();
	void Bind(void);
	static void Unbind();
protected:
	HRESULT MakeShader(void* _pData, UINT _size);

private:
	ID3D11VertexShader* m_pVS;
	ID3D11InputLayout* m_pInputLayout;
};
//----------
// ピクセルシェーダ
class PixelShader : public Shader
{
public:
	PixelShader();
	~PixelShader();
	void Bind(void);
	static void Unbind();
protected:
	HRESULT MakeShader(void* _pData, UINT _size);
private:
	ID3D11PixelShader* m_pPS;
};

#endif
