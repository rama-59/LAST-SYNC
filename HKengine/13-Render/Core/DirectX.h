#ifndef __DIRECTX_H__
#define __DIRECTX_H__

#include <d3d11.h>

#pragma comment(lib, "d3d11.lib")

// 呼び出し側では1文として扱い、解放後のポインタを再利用しないようにします。
#define SAFE_RELEASE(p) \
    do \
    { \
        if (p) \
        { \
            p->Release(); \
            p = nullptr; \
        } \
    } while (0)

class RenderTarget;
class DepthStencil;

enum BLEND_MODE
{
	BLEND_NONE,
	BLEND_ALPHA,
	BLEND_ADD,
	BLEND_ADDALPHA,
	BLEND_SUB,
	BLEND_SCREEN,
	BLEND_MAX
};

enum SAMPLER_STATE
{
	SAMPLER_LINEAR,
	SAMPLER_POINT,
	SAMPLER_SHADOW,
	SAMPLER_MAX
};

enum DEPTH_STATE
{
	DEPTH_ENABLE_WRITE_TEST,
	DEPTH_ENABLE_TEST,
	DEPTH_DISABLE,
	DEPTH_OCCLUDED_READ_ONLY,
	DEPTH_MAX
};

ID3D11Device* GetDevice();
ID3D11DeviceContext* GetContext();
IDXGISwapChain* GetSwapChain();

HRESULT InitDirectX(HWND _hWnd, UINT _width, UINT _height, bool _fullscreen);
void UninitDirectX();
void SwapDirectX();

void SetRenderTargets(UINT _num, RenderTarget** _ppViews, DepthStencil* _pView);
void SetCullingMode(D3D11_CULL_MODE _cull);
void SetDepthTest(DEPTH_STATE _state);
void SetBlendMode(BLEND_MODE _blend);
void SetSamplerState(SAMPLER_STATE _state, UINT _slot = 0);
void SetShadowRasterizerState(int _depthBias = 1000, float _slopeScaledDepthBias = 1.5f);

#endif
