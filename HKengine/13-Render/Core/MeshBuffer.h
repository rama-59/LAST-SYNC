#ifndef __MESH_BUFFER_H__
#define __MESH_BUFFER_H__

#include "DirectX.h"

class MeshBuffer
{
public:
	struct Description
	{
		const void* m_pVtx;
		UINT m_vtxSize;
		UINT m_vtxCount;
		bool m_isWrite;
		const void* m_pIdx;
		UINT m_idxSize;
		UINT m_idxCount;
		D3D11_PRIMITIVE_TOPOLOGY m_topology;
	};
public:
	MeshBuffer(const Description& _desc);
	~MeshBuffer();

	void Draw(int _count = 0);
	HRESULT Write(void* _pVtx);
	ID3D11Buffer* GetVertexBuffer();
	bool IsValid() const;
	HRESULT GetResult() const;

private:
	HRESULT CreateVertexBuffer(const void* _pIdx, UINT _size, UINT _count, bool _isWrite);
	HRESULT CreateIndexBuffer(const void* _pVtx, UINT _size, UINT _count);

private:

	ID3D11Buffer* m_pVtxBuffer;
	ID3D11Buffer* m_pIdxBuffer;
	Description m_desc;
	HRESULT m_result;

};

#endif // __MESH_BUFFER_H__
