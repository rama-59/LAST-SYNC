#ifndef __TEXTURE_H__
#define __TEXTURE_H__

#include <cstddef>

#include "DirectX.h"

/// <summary>
/// �e�N�X�`��
/// </summary>
class Texture
{
public:
	Texture();
	virtual ~Texture();
	HRESULT Create(const char* _fileName);
	/**
	 * @brief PNGやJPGなどの圧縮バイト列からテクスチャを生成します。
	 * @param[in] _data 圧縮画像の先頭アドレスです。
	 * @param[in] _size 圧縮画像のバイト数です。
	 * @return 生成結果を示すHRESULTです。
	 */
	HRESULT CreateFromMemory(const void* _data, std::size_t _size);
	HRESULT Create(DXGI_FORMAT _format, UINT _width, UINT _height, const void* _pData = nullptr);

	UINT GetWidth() const;
	UINT GetHeight() const;
	ID3D11ShaderResourceView* GetResource() const;

protected:
	D3D11_TEXTURE2D_DESC MakeTexDesc(DXGI_FORMAT _format, UINT _width, UINT _height);
	virtual HRESULT CreateResource(D3D11_TEXTURE2D_DESC &_desc, const void* _pData);

protected:
	UINT m_width;	///< ����
	UINT m_height;	///< �c��
	ID3D11ShaderResourceView *m_pSRV;
	ID3D11Texture2D* m_pTex;
};

/// <summary>
/// �����_�[�^�[�Q�b�g
/// </summary>
class RenderTarget : public Texture
{
public:
	RenderTarget();
	~RenderTarget();
	void Clear(const float* _color);
	HRESULT Create(DXGI_FORMAT _format, UINT _width, UINT _height);
	HRESULT CreateFromScreen();
	ID3D11RenderTargetView* GetView() const;

protected:
	virtual HRESULT CreateResource(D3D11_TEXTURE2D_DESC& _desc, const void* _pData = nullptr);

private:
	ID3D11RenderTargetView* m_pRTV;
};

/// <summary>
/// �[�x�e�N�X�`��
/// </summary>
class DepthStencil : public Texture
{
public:
	DepthStencil();
	~DepthStencil();
	void Clear();
	HRESULT Create(UINT _width, UINT _height, bool _useStencil);
	ID3D11DepthStencilView* GetView() const;

protected:
	virtual HRESULT CreateResource(D3D11_TEXTURE2D_DESC& _desc, const void* _pData = nullptr);

private:
	ID3D11DepthStencilView* m_pDSV;
};

#endif // __TEXTURE_H__
