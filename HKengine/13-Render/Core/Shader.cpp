#include "Shader.h"
#include <d3dcompiler.h>
#include <stdio.h>

#pragma comment(lib, "d3dcompiler.lib")

//----------
// ��{�N���X
Shader::Shader(KIND _kind)
	: m_kind(_kind)
{
}
Shader::~Shader()
{
	for (ID3D11Buffer*& buffer : m_pBuffers)
	{
		SAFE_RELEASE(buffer);
	}
	for (ID3D11ShaderResourceView*& texture : m_pTextures)
	{
		SAFE_RELEASE(texture);
	}
}
HRESULT Shader::Compile(
	const char* _pCode,
	ID3DInclude* _pInclude,
	std::string* _errorMessage)
{
	static const char *pTargetList[] = 
	{
		"vs_5_0",
		"ps_5_0"
	};

	HRESULT hr;
	ID3DBlob *pBlob;
	ID3DBlob *error;
	UINT compileFlag = 0;
#ifdef _DEBUG
	compileFlag = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
	compileFlag = D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif
	hr = D3DCompile(_pCode, strlen(_pCode), nullptr, nullptr, _pInclude,
		"main", pTargetList[m_kind], compileFlag, 0, &pBlob, &error);
	if (FAILED(hr))
	{
		if (_errorMessage != nullptr && error != nullptr)
		{
			_errorMessage->assign(
				static_cast<const char*>(error->GetBufferPointer()),
				error->GetBufferSize());
		}
		SAFE_RELEASE(error);
		return hr;
	}

	// �V�F�[�_�쐬
	hr = Make(pBlob->GetBufferPointer(), (UINT)pBlob->GetBufferSize());
	SAFE_RELEASE(pBlob);
	SAFE_RELEASE(error);
	return hr;
}

void Shader::WriteBuffer(UINT _slot, void* _pData)
{
	// 未使用の定数バッファは最適化で削除され、そのスロットはnullptrのままになります。
	// 特にReleaseビルドで発生するため、nullptrなら書き込みを行いません。
	if (_slot < m_pBuffers.size() && m_pBuffers[_slot] != nullptr)
	{
		GetContext()->UpdateSubresource(m_pBuffers[_slot], 0, nullptr, _pData, 0, 0);
	}
}
void Shader::SetTexture(UINT _slot, Texture* _tex)
{
	ID3D11ShaderResourceView* resource = nullptr;
	if (_tex != nullptr)
	{
		resource = _tex->GetResource();
	}
	SetShaderResource(_slot, resource);
}

// 生のシェーダーリソースを指定スロットへ設定する関数
void Shader::SetShaderResource(UINT _slot, ID3D11ShaderResourceView* _resource)
{
	if (_slot >= m_pTextures.size())
	{
		return;
	}

	if (_resource != nullptr)
	{
		_resource->AddRef();
	}
	SAFE_RELEASE(m_pTextures[_slot]);
	m_pTextures[_slot] = _resource;
	switch (m_kind)
	{
	case VERTEX:
	    GetContext()->VSSetShaderResources(_slot, 1, &_resource);
	    break;
	case PIXEL:
	    GetContext()->PSSetShaderResources(_slot, 1, &_resource);
	    break;
	}
}

HRESULT Shader::Make(void* _pData, UINT _size)
{
	HRESULT hr;
	ID3D11Device* pDevice = GetDevice();

	// ��͗p�̃��t���N�V�����쐬
	ID3D11ShaderReflection* pReflection;
	hr = D3DReflect(_pData, _size, IID_PPV_ARGS(&pReflection));
	if (FAILED(hr))
	{
		return hr;
	}

	// �萔�o�b�t�@�쐬
	D3D11_SHADER_DESC shaderDesc;
	pReflection->GetDesc(&shaderDesc);
	for (UINT i = 0; i < shaderDesc.ConstantBuffers; ++i)
	{
		// �V�F�[�_�[�̒萔�o�b�t�@�̏����擾
		D3D11_SHADER_BUFFER_DESC shaderBufDesc;
		ID3D11ShaderReflectionConstantBuffer* cbuf = pReflection->GetConstantBufferByIndex(i);
		cbuf->GetDesc(&shaderBufDesc);
		D3D11_SHADER_INPUT_BIND_DESC bindingDesc{};
		if (FAILED(pReflection->GetResourceBindingDescByName(shaderBufDesc.Name, &bindingDesc)))
		{
			SAFE_RELEASE(pReflection);
			return E_FAIL;
		}
		if (m_pBuffers.size() <= bindingDesc.BindPoint)
		{
			m_pBuffers.resize(bindingDesc.BindPoint + 1, nullptr);
		}

		// �쐬����o�b�t�@�̏��
		D3D11_BUFFER_DESC bufDesc = {};
		bufDesc.ByteWidth = shaderBufDesc.Size;
		bufDesc.Usage = D3D11_USAGE_DEFAULT;
		bufDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

		// �o�b�t�@�̍쐬
		hr = pDevice->CreateBuffer(&bufDesc, nullptr, &m_pBuffers[bindingDesc.BindPoint]);
		if (FAILED(hr))
		{
			SAFE_RELEASE(pReflection);
			return hr;
		}
	}
	// テクスチャのregister(tN)を保持できるサイズを確保します。
	for (UINT bindingIndex = 0; bindingIndex < shaderDesc.BoundResources; ++bindingIndex)
	{
		D3D11_SHADER_INPUT_BIND_DESC bindingDesc{};
		const HRESULT bindingResult = pReflection->GetResourceBindingDesc(bindingIndex, &bindingDesc);
		if (SUCCEEDED(bindingResult) && bindingDesc.Type == D3D_SIT_TEXTURE)
		{
			const std::size_t requiredSize = bindingDesc.BindPoint + bindingDesc.BindCount;
			if (m_pTextures.size() < requiredSize)
			{
				m_pTextures.resize(requiredSize, nullptr);
			}
		}
	}
	SAFE_RELEASE(pReflection);

	return MakeShader(_pData, _size);
}

//----------
// ���_�V�F�[�_
VertexShader::VertexShader()
	: Shader(Shader::VERTEX)
	, m_pVS(nullptr)
	, m_pInputLayout(nullptr)
{
}

VertexShader::~VertexShader()
{
	SAFE_RELEASE(m_pInputLayout);
	SAFE_RELEASE(m_pVS);
}

void VertexShader::Bind(void)
{
	ID3D11DeviceContext* pContext =	GetContext();
	pContext->VSSetShader(m_pVS, NULL, 0);
	pContext->IASetInputLayout(m_pInputLayout);
	for (int i = 0; i < m_pBuffers.size(); ++i)
	{
		pContext->VSSetConstantBuffers(i, 1, &m_pBuffers[i]);
	}
	for (int i = 0; i < m_pTextures.size(); ++i)
	{
		pContext->VSSetShaderResources(i, 1, &m_pTextures[i]);
	}
}
void VertexShader::Unbind(void)
{
	GetContext()->VSSetShader(nullptr, nullptr, 0);
}
HRESULT VertexShader::MakeShader(void* _pData, UINT _size)
{
	HRESULT hr;
	ID3D11Device* pDevice = GetDevice();
	
	// �V�F�[�_�[�쐬
	hr = pDevice->CreateVertexShader(_pData, _size, NULL, &m_pVS);
	if (FAILED(hr))
	{
		return hr;
	}

	/*
	�V�F�[�_�쐬���ɃV�F�[�_���t���N�V������ʂ��ăC���v�b�g���C�A�E�g���擾
	�Z�}���e�B�N�X�̔z�u�Ȃǂ��环�ʎq���쐬
	���ʎq���o�^�ρ��ė��p�A�Ȃ���ΐV�K�쐬
	https://blog.techlab-xe.net/dxc-shader-reflection/
	*/

	ID3D11ShaderReflection *pReflection;
	D3D11_SHADER_DESC shaderDesc;
	D3D11_INPUT_ELEMENT_DESC* pInputDesc;
	D3D11_SIGNATURE_PARAMETER_DESC sigDesc;

	DXGI_FORMAT formats[][4] =
	{
		{
			DXGI_FORMAT_R32_UINT,
			DXGI_FORMAT_R32G32_UINT,
			DXGI_FORMAT_R32G32B32_UINT,
			DXGI_FORMAT_R32G32B32A32_UINT,
		}, {
			DXGI_FORMAT_R32_SINT,
			DXGI_FORMAT_R32G32_SINT,
			DXGI_FORMAT_R32G32B32_SINT,
			DXGI_FORMAT_R32G32B32A32_SINT,
		}, {
			DXGI_FORMAT_R32_FLOAT,
			DXGI_FORMAT_R32G32_FLOAT,
			DXGI_FORMAT_R32G32B32_FLOAT,
			DXGI_FORMAT_R32G32B32A32_FLOAT,
		},
	};

	hr = D3DReflect(_pData, _size, IID_PPV_ARGS(&pReflection));
	if (FAILED(hr))
	{
		return hr;
	}

	pReflection->GetDesc(&shaderDesc);
	pInputDesc = new D3D11_INPUT_ELEMENT_DESC[shaderDesc.InputParameters];
	for(UINT i = 0; i < shaderDesc.InputParameters; ++ i)
	{
		pReflection->GetInputParameterDesc(i, &sigDesc);
		pInputDesc[i].SemanticName = sigDesc.SemanticName;
		pInputDesc[i].SemanticIndex = sigDesc.SemanticIndex;

		// http://marupeke296.com/TIPS_No17_Bit.html
		BYTE elementCount = sigDesc.Mask;
		elementCount = (elementCount & 0x05) + ((elementCount >> 1) & 0x05);
		elementCount = (elementCount & 0x03) + ((elementCount >> 2) & 0x03);

		switch (sigDesc.ComponentType)
		{
			case D3D_REGISTER_COMPONENT_UINT32:
				pInputDesc[i].Format = formats[0][elementCount - 1];
				break;
			case D3D_REGISTER_COMPONENT_SINT32:
				pInputDesc[i].Format = formats[1][elementCount - 1];
				break;
			case D3D_REGISTER_COMPONENT_FLOAT32:
				pInputDesc[i].Format = formats[2][elementCount - 1];
				break;
		}
		pInputDesc[i].InputSlot = 0;
		// 先頭属性だけ位置を指定し、以降は直前の属性に続けて配置します。
		if (i == 0)
		{
			pInputDesc[i].AlignedByteOffset = 0;
		}
		else
		{
			pInputDesc[i].AlignedByteOffset = D3D11_APPEND_ALIGNED_ELEMENT;
		}
		pInputDesc[i].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
		pInputDesc[i].InstanceDataStepRate = 0;
	}

	hr = pDevice->CreateInputLayout(
		pInputDesc, shaderDesc.InputParameters,
		_pData, _size, &m_pInputLayout
	);
	
	delete[] pInputDesc;
	SAFE_RELEASE(pReflection);
	return hr;
}

//----------
// �s�N�Z���V�F�[�_
PixelShader::PixelShader()
	: Shader(Shader::PIXEL)
	, m_pPS(nullptr)
{
}
PixelShader::~PixelShader()
{
	SAFE_RELEASE(m_pPS);
}
void PixelShader::Bind(void)
{
	ID3D11DeviceContext* pContext = GetContext();
	pContext->PSSetShader(m_pPS, nullptr, 0);
	for (int i = 0; i < m_pBuffers.size(); ++i)
	{
		pContext->PSSetConstantBuffers(i, 1, &m_pBuffers[i]);
	}
	for (int i = 0; i < m_pTextures.size(); ++i)
	{
		pContext->PSSetShaderResources(i, 1, &m_pTextures[i]);
	}
}
void PixelShader::Unbind(void)
{
	GetContext()->PSSetShader(nullptr, nullptr, 0);
}
HRESULT PixelShader::MakeShader(void* _pData, UINT _size)
{
	return GetDevice()->CreatePixelShader(_pData, _size, NULL, &m_pPS);
}

