#include "MeshBuffer.h"

#include <algorithm>
#include <limits>
#include <new>

MeshBuffer::MeshBuffer(const Description& _desc)
	: m_pVtxBuffer(nullptr), m_pIdxBuffer(nullptr), m_desc{}, m_result(E_FAIL)
{
	// Descriptionのポインタは呼び出し元配列を指すため、所有コピーを作るまで保持しません。
	m_desc = _desc;
	m_desc.m_pVtx = nullptr;
	m_desc.m_pIdx = nullptr;

	if (_desc.m_pVtx == nullptr || _desc.m_vtxSize == 0 || _desc.m_vtxCount == 0
		|| _desc.m_vtxCount > (std::numeric_limits<UINT>::max)() / _desc.m_vtxSize)
	{
		m_result = E_INVALIDARG;
		return;
	}

	m_result = CreateVertexBuffer(_desc.m_pVtx, _desc.m_vtxSize, _desc.m_vtxCount, _desc.m_isWrite);
	if (FAILED(m_result))
	{
		return;
	}

	if (_desc.m_idxCount > 0)
	{
		if (_desc.m_pIdx == nullptr || _desc.m_idxSize == 0
			|| _desc.m_idxCount > (std::numeric_limits<UINT>::max)() / _desc.m_idxSize)
		{
			m_result = E_INVALIDARG;
			return;
		}
		m_result = CreateIndexBuffer(_desc.m_pIdx, _desc.m_idxSize, _desc.m_idxCount);
		if (FAILED(m_result))
		{
			return;
		}
	}

	const rsize_t vtxMemSize = static_cast<rsize_t>(_desc.m_vtxSize) * _desc.m_vtxCount;
	void* pVtx = new (std::nothrow) char[vtxMemSize];
	bool isVertexCopied = false;
	if (pVtx != nullptr)
	{
		isVertexCopied = memcpy_s(pVtx, vtxMemSize, _desc.m_pVtx, vtxMemSize) == 0;
	}
	if (!isVertexCopied)
	{
		delete[] static_cast<char*>(pVtx);
		m_result = E_OUTOFMEMORY;
		return;
	}
	m_desc.m_pVtx = pVtx;

	if (_desc.m_idxCount > 0)
	{
		const rsize_t idxMemSize = static_cast<rsize_t>(_desc.m_idxSize) * _desc.m_idxCount;
		void* pIdx = new (std::nothrow) char[idxMemSize];
		bool isIndexCopied = false;
		if (pIdx != nullptr)
		{
			isIndexCopied = memcpy_s(pIdx, idxMemSize, _desc.m_pIdx, idxMemSize) == 0;
		}
		if (!isIndexCopied)
		{
			delete[] static_cast<char*>(pIdx);
			delete[] static_cast<const char*>(m_desc.m_pVtx);
			m_desc.m_pVtx = nullptr;
			m_result = E_OUTOFMEMORY;
			return;
		}
		m_desc.m_pIdx = pIdx;
	}

	m_result = S_OK;
}

MeshBuffer::~MeshBuffer()
{
	delete[] static_cast<const char*>(m_desc.m_pIdx);
	delete[] static_cast<const char*>(m_desc.m_pVtx);
	SAFE_RELEASE(m_pIdxBuffer);
	SAFE_RELEASE(m_pVtxBuffer);
}

HRESULT MeshBuffer::CreateVertexBuffer(const void* _pVtx, UINT _size, UINT _count, bool _isWrite)
{
	if (GetDevice() == nullptr || _pVtx == nullptr || _size == 0 || _count == 0
		|| _count > (std::numeric_limits<UINT>::max)() / _size)
	{
		return E_INVALIDARG;
	}

	D3D11_BUFFER_DESC bufDesc = {};
	bufDesc.ByteWidth = _size * _count;
	bufDesc.Usage = D3D11_USAGE_DEFAULT;
	bufDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	if (_isWrite)
	{
		bufDesc.Usage = D3D11_USAGE_DYNAMIC;
		bufDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	}

	D3D11_SUBRESOURCE_DATA subResource = {};
	subResource.pSysMem = _pVtx;

	return GetDevice()->CreateBuffer(&bufDesc, &subResource, &m_pVtxBuffer);
}

HRESULT MeshBuffer::CreateIndexBuffer(const void* _pIdx, UINT _size, UINT _count)
{
	if (GetDevice() == nullptr || _pIdx == nullptr || _count == 0 || _size == 0
		|| _count > (std::numeric_limits<UINT>::max)() / _size)
	{
		return E_INVALIDARG;
	}

	switch (_size)
	{
	default:
		return E_INVALIDARG;
	case 2:
	case 4:
		break;
	}

	D3D11_BUFFER_DESC bufDesc = {};
	bufDesc.ByteWidth = _size * _count;
	bufDesc.Usage = D3D11_USAGE_DEFAULT;
	bufDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
	D3D11_SUBRESOURCE_DATA subResource = {};
	subResource.pSysMem = _pIdx;

	return GetDevice()->CreateBuffer(&bufDesc, &subResource, &m_pIdxBuffer);
}

void MeshBuffer::Draw(int _count)
{
	ID3D11DeviceContext* pContext = GetContext();
	if (!IsValid() || pContext == nullptr)
	{
		return;
	}
	const UINT stride = m_desc.m_vtxSize;
	UINT offset = 0;

	pContext->IASetPrimitiveTopology(m_desc.m_topology);

	pContext->IASetVertexBuffers(0, 1, &m_pVtxBuffer, &stride, &offset);

	if (m_desc.m_idxCount > 0)
	{
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		switch (m_desc.m_idxSize)
		{
		case 4:
		    format = DXGI_FORMAT_R32_UINT;
		    break;
		case 2:
		    format = DXGI_FORMAT_R16_UINT;
		    break;
		default: return;
		}
		pContext->IASetIndexBuffer(m_pIdxBuffer, format, 0);
		// 正の指定数がある場合だけ上限を設け、未指定時は全要素を描画します。
		UINT drawCount = m_desc.m_idxCount;
		if (_count > 0)
		{
			drawCount = (std::min)(static_cast<UINT>(_count), m_desc.m_idxCount);
		}
		if (drawCount > 0)
		{
			pContext->DrawIndexed(drawCount, 0, 0);
		}
	}
	else
	{
		UINT drawCount = m_desc.m_vtxCount;
		if (_count > 0)
		{
			drawCount = (std::min)(static_cast<UINT>(_count), m_desc.m_vtxCount);
		}
		if (drawCount > 0)
		{
			pContext->Draw(drawCount, 0);
		}
	}
}

HRESULT MeshBuffer::Write(void* _pVtx)
{
	if (!m_desc.m_isWrite || _pVtx == nullptr || !IsValid()
		|| GetDevice() == nullptr || GetContext() == nullptr)
	{
		return E_FAIL;
	}

	D3D11_MAPPED_SUBRESOURCE mapResource{};
	const HRESULT hr = GetContext()->Map(
		m_pVtxBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapResource);
	if (SUCCEEDED(hr))
	{
		const rsize_t size = static_cast<rsize_t>(m_desc.m_vtxCount) * m_desc.m_vtxSize;
		if (memcpy_s(mapResource.pData, size, _pVtx, size) != 0)
		{
			GetContext()->Unmap(m_pVtxBuffer, 0);
			return E_FAIL;
		}
		GetContext()->Unmap(m_pVtxBuffer, 0);
	}
	return hr;
}

ID3D11Buffer* MeshBuffer::GetVertexBuffer()
{
	return m_pVtxBuffer;
}

bool MeshBuffer::IsValid() const
{
	return SUCCEEDED(m_result)
		&& m_pVtxBuffer != nullptr
		&& (m_desc.m_idxCount == 0 || m_pIdxBuffer != nullptr);
}

HRESULT MeshBuffer::GetResult() const
{
	return m_result;
}

