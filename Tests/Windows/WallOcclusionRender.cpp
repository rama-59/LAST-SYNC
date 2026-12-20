// 配布マップをD3D11 WARPでオフスクリーン描画し、除外の有無で全画素の物体IDを比較します。
#include "HKClientRuntime/Presentation/Visibility/WallOcclusion.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace DirectX;
using Microsoft::WRL::ComPtr;
namespace
{
    constexpr unsigned W = 640, H = 360;
    struct Shape { BoundingOrientedBox box; BoundingBox bounds; };
    struct Vertex { XMFLOAT4 clip; unsigned id; };
    // SDKの失敗を試験失敗として扱います。
    void Require(HRESULT hr) { if (FAILED(hr)) throw std::runtime_error("D3D11 " + std::to_string(hr)); }

    // Copper Basinの不透明な箱を、クライアントと同じ位置・回転・倍率で読みます。
    std::vector<Shape> Load(const char* file)
    {
        std::ifstream input(file);
        if (!input) throw std::runtime_error("map unavailable");
        std::vector<Shape> shapes;
        for (std::string line; std::getline(input,line);)
        {
            std::istringstream in(line); std::string token,name,type; XMFLOAT3 p,r,s;
            if (!(in>>token) || token!="object") continue;
            in >> std::quoted(name) >> type;
            if (type=="PlayerSpawn") continue;
            if (type!="Box" || !(in>>p.x>>p.y>>p.z>>r.x>>r.y>>r.z>>s.x>>s.y>>s.z))
                throw std::runtime_error("unexpected map geometry");
            Shape shape{};
            auto q=XMQuaternionRotationRollPitchYaw(XMConvertToRadians(r.x),XMConvertToRadians(r.y),XMConvertToRadians(r.z));
            shape.box.Center=p; shape.box.Extents={std::abs(s.x)*.5f,std::abs(s.y)*.5f,std::abs(s.z)*.5f};
            XMStoreFloat4(&shape.box.Orientation,q);
            XMFLOAT3 c[8]; shape.box.GetCorners(c); BoundingBox::CreateFromPoints(shape.bounds,8,c,sizeof(c[0]));
            shapes.push_back(shape);
        }
        if (shapes.empty()) throw std::runtime_error("empty map"); return shapes;
    }

    struct Raster
    {
        ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c;
        ComPtr<ID3D11Texture2D> color,read,depth; ComPtr<ID3D11RenderTargetView> rt;
        ComPtr<ID3D11DepthStencilView> ds; ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps;
        ComPtr<ID3D11InputLayout> layout; ComPtr<ID3D11RasterizerState> raster;
        // 実機GPUの画面を使わず、各ピクセルに最前面の物体番号を書き込みます。
        Raster()
        {
            Require(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c));
            D3D11_TEXTURE2D_DESC td{}; td.Width=W;td.Height=H;td.MipLevels=td.ArraySize=1;td.SampleDesc.Count=1;
            td.Format=DXGI_FORMAT_R32_UINT;td.BindFlags=D3D11_BIND_RENDER_TARGET;
            Require(d->CreateTexture2D(&td,nullptr,&color));Require(d->CreateRenderTargetView(color.Get(),nullptr,&rt));
            td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            Require(d->CreateTexture2D(&td,nullptr,&read));td.BindFlags=D3D11_BIND_DEPTH_STENCIL;td.Usage=D3D11_USAGE_DEFAULT;
            td.CPUAccessFlags=0;td.Format=DXGI_FORMAT_D24_UNORM_S8_UINT;
            Require(d->CreateTexture2D(&td,nullptr,&depth));Require(d->CreateDepthStencilView(depth.Get(),nullptr,&ds));
            const char* src="struct V{float4 p:POSITION;uint id:COLOR;}; struct O{float4 p:SV_Position;nointerpolation uint id:COLOR;};"
                "O VS(V i){O o;o.p=i.p;o.id=i.id;return o;} uint PS(O o):SV_Target{return o.id;}";
            ComPtr<ID3DBlob> v,p;Require(D3DCompile(src,strlen(src),nullptr,nullptr,nullptr,"VS","vs_5_0",0,0,&v,nullptr));
            Require(D3DCompile(src,strlen(src),nullptr,nullptr,nullptr,"PS","ps_5_0",0,0,&p,nullptr));
            Require(d->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vs));
            Require(d->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&ps));
            D3D11_INPUT_ELEMENT_DESC fields[]={{"POSITION",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"COLOR",0,DXGI_FORMAT_R32_UINT,0,16,D3D11_INPUT_PER_VERTEX_DATA,0}};
            Require(d->CreateInputLayout(fields,2,v->GetBufferPointer(),v->GetBufferSize(),&layout));
            D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=FALSE;
            Require(d->CreateRasterizerState(&rd,&raster));c->RSSetState(raster.Get());
            D3D11_VIEWPORT vp{0,0,float(W),float(H),0,1};c->RSSetViewports(1,&vp);
            c->IASetInputLayout(layout.Get());c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            D3D11_DEPTH_STENCIL_DESC dd{}; dd.DepthEnable=TRUE; dd.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;
            dd.DepthFunc=D3D11_COMPARISON_LESS_EQUAL; ComPtr<ID3D11DepthStencilState> depthState;
            Require(d->CreateDepthStencilState(&dd,&depthState));c->OMSetDepthStencilState(depthState.Get(),0);
            c->VSSetShader(vs.Get(),nullptr,0);c->PSSetShader(ps.Get(),nullptr,0);c->OMSetRenderTargets(1,rt.GetAddressOf(),ds.Get());
        }
        // 実際の三角形を描き、読み戻した全画素を返します。
        std::vector<unsigned> Draw(const std::vector<Vertex>& vertices,const std::vector<unsigned>& draws)
        {
            D3D11_BUFFER_DESC bd{};bd.BindFlags=D3D11_BIND_VERTEX_BUFFER;bd.ByteWidth=UINT(vertices.size()*sizeof(Vertex));
            D3D11_SUBRESOURCE_DATA data{vertices.data(),0,0};ComPtr<ID3D11Buffer> buf;Require(d->CreateBuffer(&bd,&data,&buf));
            UINT stride=sizeof(Vertex),offset=0;c->IASetVertexBuffers(0,1,buf.GetAddressOf(),&stride,&offset);
            const float bg[4]{};c->ClearRenderTargetView(rt.Get(),bg);c->ClearDepthStencilView(ds.Get(),D3D11_CLEAR_DEPTH,1,0);
            for (auto id:draws)c->Draw(36,id*36);
            c->CopyResource(read.Get(),color.Get());D3D11_MAPPED_SUBRESOURCE map{};
            Require(c->Map(read.Get(),0,D3D11_MAP_READ,0,&map));std::vector<unsigned> pixels(W*H);
            for(unsigned y=0;y<H;++y)std::memcpy(pixels.data()+y*W,static_cast<const char*>(map.pData)+y*map.RowPitch,W*4);
            c->Unmap(read.Get(),0);return pixels;
        }
    };

    // 現行通常パスと同じ左右上下の4平面による除外を再現します。
    bool OnScreen(const BoundingBox& b, FXMMATRIX vp)
    {
        const XMMATRIX t=XMMatrixTranspose(vp);
        XMVECTOR planes[]={t.r[3]+t.r[0],t.r[3]-t.r[0],t.r[3]+t.r[1],t.r[3]-t.r[1]};
        for(auto plane:planes)
            if(b.Intersects(XMVectorAdd(XMPlaneNormalize(plane),XMVectorSet(0,0,0,.001f)))==BACK)return false;
        return true;
    }

    // 同じ視点・順番で描画し、中心街・壁際・俯瞰からの結果と判定時間を記録します。
    unsigned Compare(Raster& renderer,const std::vector<Shape>& shapes,const WallOcclusion& walls,XMFLOAT3 eye,XMFLOAT3 look)
    {
        const auto e=XMLoadFloat3(&eye);const auto f=XMVector3Normalize(XMVectorSubtract(XMLoadFloat3(&look),e));
        const auto vp=XMMatrixLookToLH(e,f,XMVectorSet(0,1,0,0))*XMMatrixPerspectiveFovLH(XMConvertToRadians(60.f),float(W)/H,.2f,1000);
        WallOcclusion::View view{eye,{},.2f,1000};XMStoreFloat3(&view.forward,f);
        std::vector<Vertex> vertices;std::vector<unsigned> before,after;
        constexpr unsigned indices[]={0,1,2,1,3,2,4,6,5,5,6,7,0,4,1,1,4,5,2,3,6,3,7,6,
                                      0,2,4,2,6,4,1,5,3,3,5,7};
        for(unsigned i=0;i<shapes.size();++i)
        {
            const auto& s=shapes[i]; if(OnScreen(s.bounds,vp))before.push_back(i);
            for(auto k:indices)
            {
                const auto p=XMVectorSet(k&1?s.box.Extents.x:-s.box.Extents.x,k&2?s.box.Extents.y:-s.box.Extents.y,
                    k&4?s.box.Extents.z:-s.box.Extents.z,0);
                const auto world=XMVectorAdd(XMVector3Rotate(p,XMLoadFloat4(&s.box.Orientation)),XMLoadFloat3(&s.box.Center));
                Vertex v{};XMStoreFloat4(&v.clip,XMVector3Transform(world,vp));v.id=i+1;vertices.push_back(v);
            }
        }
        const auto start=std::chrono::steady_clock::now();
        for(unsigned pass=0;pass<20;++pass)
        {
            after.clear();
            for(auto i:before)if(!walls.Hides(view,shapes[i].bounds))after.push_back(i);
        }
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/20;
        const auto baseline=renderer.Draw(vertices,before),culled=renderer.Draw(vertices,after);
        if(std::count_if(baseline.begin(),baseline.end(),[](auto id){return id!=0;})<1000 || baseline!=culled)
            throw std::runtime_error("empty view or pixel mismatch");
        std::cout<<"eye="<<eye.x<<","<<eye.y<<","<<eye.z<<" draws="<<before.size()<<" -> "<<after.size()
            <<" cull_cpu_ms="<<ms<<" differing_pixels=0\n";
        return unsigned(before.size()-after.size());
    }
}

// 実マップの全画素が一致し、少なくとも一度は実際に描画数が減ることを検証します。
int main(int argc,char** argv)
{
    try
    {
        auto shapes=Load(argc>1?argv[1]:"Data/Maps/CopperBasin100.hkmap");
        WallOcclusion walls;std::vector<BoundingOrientedBox> boxes;
        for(const auto& s:shapes)boxes.push_back(s.box);
        walls.Build(std::move(boxes));Raster renderer;
        unsigned skipped=Compare(renderer,shapes,walls,{0,1.6f,0},{7,1.6f,18});
        skipped+=Compare(renderer,shapes,walls,{-136,2,-90},{-75,2,-9});
        skipped+=Compare(renderer,shapes,walls,{95,2,78},{30,2,25});
        skipped+=Compare(renderer,shapes,walls,{0,90,-180},{0,0,10});
        return skipped?0:1;
    }
    catch(const std::exception& ex){std::cerr<<ex.what()<<'\n';return 1;}
}
