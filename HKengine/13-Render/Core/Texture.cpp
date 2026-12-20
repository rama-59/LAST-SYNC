#include "Texture.h"
#include "DirectXTex/TextureLoad.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <objbase.h>
#include <string>

#include "02-Debug/Logger.h"

namespace
{
	/**
	 * @brief 呼び出しスレッドでCOMを一度だけ初期化します。
	 * @note DirectXTexのLoadFromWICFile()はWIC(COM)を使うため、
	 *       CoInitializeExが未実行だとPNG/JPGの読み込みがCO_E_NOTINITIALIZEDで失敗します。
	 *       通常はRenderSystemが初期化しますが、単体利用時の保険としてここでも確認します。
	 */
	void EnsureThreadComInitialized()
	{
		thread_local bool sIsInitialized = false;
		if (sIsInitialized)
		{
			return;
		}
		ULONG_PTR contextToken = 0;
		if (SUCCEEDED(CoGetContextToken(&contextToken)))
		{
			sIsInitialized = true;
			return;
		}
		// WICローダーの慣例に合わせてMTAで初期化します(既存のメッセージループには影響しません)。
		const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		// S_FALSE: 既に初期化済み / RPC_E_CHANGED_MODE: 別モードで初期化済み。どちらもWICは使えます。
		if (SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE)
		{
			sIsInitialized = true;
		}
	}

	/**
	 * @brief 読み込み済み画像からミップ付きSRVを生成します。
	 * @param[in] _sourceImage 読み込み済みの画像です。
	 * @param[in] _sourceMetadata 読み込み済み画像のメタデータです。
	 * @param[out] _outResourceView 生成したSRVの出力先です。
	 * @param[out] _outWidth 生成した画像幅の出力先です。
	 * @param[out] _outHeight 生成した画像高さの出力先です。
	 * @return 生成結果を示すHRESULTです。
	 */
	HRESULT CreateMipmappedResourceView(
		const DirectX::ScratchImage& _sourceImage,
		const DirectX::TexMetadata& _sourceMetadata,
		ID3D11ShaderResourceView** _outResourceView,
		UINT& _outWidth,
		UINT& _outHeight)
	{
		DirectX::TexMetadata metadata = _sourceMetadata;
		if (metadata.width >= 4096 || metadata.height >= 4096)
		{
			Logger::Warning(
				"[Texture] Large texture may consume significant VRAM. Size = "
				+ std::to_string(metadata.width) + "x" + std::to_string(metadata.height));
		}
		DirectX::ScratchImage mipChain;
		if (metadata.width > 1 || metadata.height > 1)
		{
			const HRESULT mipResult = DirectX::GenerateMipMaps(
				_sourceImage.GetImages(), _sourceImage.GetImageCount(), metadata,
				DirectX::TEX_FILTER_DEFAULT, 0, mipChain);
			if (SUCCEEDED(mipResult))
			{
				metadata = mipChain.GetMetadata();
			}
		}

		const DirectX::ScratchImage* textureImage = &_sourceImage;
		// ミップ画像を生成できなかった場合は、読み込んだ元画像を使います。
		if (mipChain.GetImageCount() > 0)
		{
			textureImage = &mipChain;
		}
		const HRESULT result = DirectX::CreateShaderResourceView(
			GetDevice(), textureImage->GetImages(), textureImage->GetImageCount(),
			metadata, _outResourceView);
		if (SUCCEEDED(result))
		{
			_outWidth = static_cast<UINT>(metadata.width);
			_outHeight = static_cast<UINT>(metadata.height);
		}
		return result;
	}
}

/// <summary>
/// テクスチャ
/// </summary>
Texture::Texture()
	: m_width(0), m_height(0)
	, m_pTex(nullptr)
	, m_pSRV(nullptr)
{
}
Texture::~Texture()
{
	SAFE_RELEASE(m_pSRV);
	SAFE_RELEASE(m_pTex);
}
/**
 * @brief 画像ファイルを読み込み、ミップマップ付きテクスチャを生成します。
 * @param[in] _fileName 読み込む画像ファイルのパスです。
 * @return 生成結果を示すHRESULTを返します。
 */
HRESULT Texture::Create(const char* _fileName)
{
	HRESULT hr = S_OK;

	// WIC読み込みに備えてCOMを初期化します。
	EnsureThreadComInitialized();

	if (_fileName == nullptr || *_fileName == '\0')
	{
		return E_INVALIDARG;
	}

	// 文字変換。固定バッファを超えるパスや変換失敗を未初期化のまま渡しません。
	wchar_t wPath[MAX_PATH]{};
	const int wLen = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, _fileName, -1, wPath, MAX_PATH);
	if (wLen <= 0 || wLen >= MAX_PATH)
	{
		return E_FAIL;
	}

	// ファイル別読み込み
	DirectX::TexMetadata mdata;
	DirectX::ScratchImage image;
	std::string extension = std::filesystem::path(_fileName).extension().string();
	std::transform(
		extension.begin(), extension.end(), extension.begin(),
		[](unsigned char _character)
		{
			return static_cast<char>(std::tolower(_character));
		});
	if (extension == ".tga")
	{
		hr = DirectX::LoadFromTGAFile(wPath, &mdata, image);
	}
	else if (extension == ".dds")
	{
		hr = DirectX::LoadFromDDSFile(wPath, DirectX::DDS_FLAGS::DDS_FLAGS_NONE, &mdata, image);
	}
	else
	{
		hr = DirectX::LoadFromWICFile(wPath, DirectX::WIC_FLAGS::WIC_FLAGS_NONE, &mdata, image);
	}
	if (FAILED(hr))
	{
		return hr;
	}

	return CreateMipmappedResourceView(image, mdata, &m_pSRV, m_width, m_height);
}

HRESULT Texture::CreateFromMemory(const void* _data, std::size_t _size)
{
	if (_data == nullptr || _size == 0)
	{
		return E_INVALIDARG;
	}

	EnsureThreadComInitialized();
	DirectX::TexMetadata metadata;
	DirectX::ScratchImage image;
	HRESULT result = DirectX::LoadFromWICMemory(
		_data, _size, DirectX::WIC_FLAGS::WIC_FLAGS_NONE, &metadata, image);
	if (FAILED(result) && _size >= 4 && std::memcmp(_data, "DDS ", 4) == 0)
	{
		result = DirectX::LoadFromDDSMemory(
			_data, _size, DirectX::DDS_FLAGS::DDS_FLAGS_NONE, &metadata, image);
	}
	if (FAILED(result))
	{
		return result;
	}
	return CreateMipmappedResourceView(image, metadata, &m_pSRV, m_width, m_height);
}
HRESULT Texture::Create(DXGI_FORMAT _format, UINT _width, UINT _height, const void* _pData)
{
	D3D11_TEXTURE2D_DESC desc = MakeTexDesc(_format, _width, _height);
	return CreateResource(desc, _pData);
}

UINT Texture::GetWidth() const
{
	return m_width;
}
UINT Texture::GetHeight() const
{
	return m_height;
}
ID3D11ShaderResourceView* Texture::GetResource() const
{
	return m_pSRV;
}

D3D11_TEXTURE2D_DESC Texture::MakeTexDesc(DXGI_FORMAT _format, UINT _width, UINT _height)
{
	D3D11_TEXTURE2D_DESC desc = {};
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.Format = _format;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	desc.Width = _width;
	desc.Height = _height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.SampleDesc.Count = 1;
	return desc;
}
HRESULT Texture::CreateResource(D3D11_TEXTURE2D_DESC& _desc, const void* _pData)
{
	HRESULT hr = E_FAIL;

	// テクスチャ作成
	D3D11_SUBRESOURCE_DATA data = {};
	data.pSysMem = _pData;
	data.SysMemPitch = _desc.Width * 4;
	const D3D11_SUBRESOURCE_DATA* initialData = nullptr;
	if (_pData)
	{
		initialData = &data;
	}
	hr = GetDevice()->CreateTexture2D(&_desc, initialData, &m_pTex);
	if (FAILED(hr))
	{
		return hr;
	}

	// 設定
	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
	switch (_desc.Format)
	{
	default:
	    srvDesc.Format = _desc.Format;
	    break;
	case DXGI_FORMAT_R32_TYPELESS:
	    srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
	    break;
	}
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	srvDesc.Texture2D.MipLevels = 1;
	// 生成
	hr = GetDevice()->CreateShaderResourceView(m_pTex, &srvDesc, &m_pSRV);
	if (SUCCEEDED(hr))
	{
		m_width = _desc.Width;
		m_height = _desc.Height;
	}
	else
	{
		SAFE_RELEASE(m_pTex);
		SAFE_RELEASE(m_pSRV);
	}
	return hr;
}

/// <summary>
/// レンダーターゲット
/// </summary>
RenderTarget::RenderTarget()
	: m_pRTV(nullptr)
{
}
RenderTarget::~RenderTarget()
{
	SAFE_RELEASE(m_pRTV);
}
void RenderTarget::Clear(const float* _color)
{
	GetContext()->ClearRenderTargetView(m_pRTV, _color);
}
HRESULT RenderTarget::Create(DXGI_FORMAT _format, UINT _width, UINT _height)
{
	D3D11_TEXTURE2D_DESC desc = MakeTexDesc(_format, _width, _height);
	desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
	return CreateResource(desc);
}
HRESULT RenderTarget::CreateFromScreen()
{
	HRESULT hr;

	// バックバッファのポインタを取得
	ID3D11Texture2D* pBackBuffer = NULL;
	hr = GetSwapChain()->GetBuffer(0, __uuidof(ID3D11Texture2D), (LPVOID*)&m_pTex);
	if (FAILED(hr))
	{
		return hr;
	}

	// バックバッファへのポインタを指定してレンダーターゲットビューを作成
	D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
	rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
	rtvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	rtvDesc.Texture2D.MipSlice = 0;
	hr = GetDevice()->CreateRenderTargetView(m_pTex, &rtvDesc, &m_pRTV);
	if (SUCCEEDED(hr))
	{
		D3D11_TEXTURE2D_DESC desc;
		m_pTex->GetDesc(&desc);
		m_width = desc.Width;
		m_height = desc.Height;
	}
	return hr;
}
ID3D11RenderTargetView* RenderTarget::GetView() const
{
	return m_pRTV;
}
HRESULT RenderTarget::CreateResource(D3D11_TEXTURE2D_DESC& _desc, const void* _pData)
{
	// テクスチャリソース作成
	HRESULT hr = Texture::CreateResource(_desc, nullptr);
	if (FAILED(hr))
	{
		return hr;
	}

	// 設定
	D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
	rtvDesc.Format = _desc.Format;
	rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;

	// 生成
	return GetDevice()->CreateRenderTargetView(m_pTex, &rtvDesc, &m_pRTV);
}

/// <summary>
/// 深度テクスチャ
/// </summary>
DepthStencil::DepthStencil()
	: m_pDSV(nullptr)
{
}
DepthStencil::~DepthStencil()
{
	SAFE_RELEASE(m_pDSV);
}
void DepthStencil::Clear()
{
	GetContext()->ClearDepthStencilView(m_pDSV, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
}
HRESULT DepthStencil::Create(UINT _width, UINT _height, bool _useStencil)
{
	// https://docs.microsoft.com/ja-jp/windows/win32/direct3d11/d3d10-graphics-programming-guide-depth-stencil#compositing
	DXGI_FORMAT format = DXGI_FORMAT_R32_TYPELESS;
	if (_useStencil)
	{
		format = DXGI_FORMAT_R24G8_TYPELESS;
	}
	D3D11_TEXTURE2D_DESC desc = MakeTexDesc(format, _width, _height);
	desc.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
	return CreateResource(desc);
}
ID3D11DepthStencilView* DepthStencil::GetView() const
{
	return m_pDSV;
}
HRESULT DepthStencil::CreateResource(D3D11_TEXTURE2D_DESC& _desc, const void* _pData)
{
	// ステンシル使用判定
	bool useStencil = (_desc.Format == DXGI_FORMAT_R24G8_TYPELESS);

	// リソース生成
	_desc.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
	HRESULT hr = Texture::CreateResource(_desc, nullptr);
	if (FAILED(hr))
	{
		return hr;
	}

	// 設定
	D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
	dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
	if (useStencil)
	{
		dsvDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
	}
	dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;

	// 生成
	return GetDevice()->CreateDepthStencilView(m_pTex, &dsvDesc, &m_pDSV);
}
