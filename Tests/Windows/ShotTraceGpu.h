#pragma once

#include <filesystem>
#include <fstream>
#include <wrl/client.h>
#include "13-Render/Core/Geometory.h"
#include "13-Render/RenderSystem.h"
#include "HKClientRuntime/Presentation/Effects/ShotTraceEffects.h"

// デスクトップを撮影せず、非表示の試験専用描画先を読み戻す GPU 回帰試験。
inline void TestShotTraceGpu()
{
    using Microsoft::WRL::ComPtr;
    using namespace std::chrono_literals;
    const auto require = [](bool ok, const char* message)
    {
        if (!ok) { throw std::runtime_error(message); }
    };
    constexpr int width = 640;
    constexpr int height = 360;
    const HWND window = CreateWindowExW(0, L"STATIC", L"Owned ribbon render test", WS_POPUP,
        0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    require(window != nullptr, "hidden render target creation failed");
    struct WindowCleanup { HWND handle; ~WindowCleanup() { DestroyWindow(handle); } } cleanup{window};
    RenderSystem renderer;
    require(renderer.Initialize(window, width, height), "render initialization failed");
    auto& camera = renderer.GetCamera();
    camera.SetViewMode(CAMERA_VIEW_MODE::FIRST_PERSON);
    camera.SetTarget({0, 1, 0});
    ShotTraceEffects effects;
    const auto now = ShotTraceEffects::Clock::now();
    ShotTraceMessage shot{1, 2, 10, {-1, 1, 4}, {1, 1, 4}, SHOT_HIT_KIND::MISS};
    const auto capture = [&]()
    {
        ComPtr<ID3D11RenderTargetView> view;
        GetContext()->OMGetRenderTargets(1, view.GetAddressOf(), nullptr);
        ComPtr<ID3D11Resource> resource;
        view->GetResource(resource.GetAddressOf());
        ComPtr<ID3D11Texture2D> texture;
        require(SUCCEEDED(resource.As(&texture)), "render texture query failed");
        D3D11_TEXTURE2D_DESC description{};
        texture->GetDesc(&description);
        description.Usage = D3D11_USAGE_STAGING;
        description.BindFlags = 0;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        description.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> staging;
        require(SUCCEEDED(GetDevice()->CreateTexture2D(&description, nullptr, staging.GetAddressOf())), "staging texture failed");
        GetContext()->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        require(SUCCEEDED(GetContext()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "GPU readback failed");
        std::vector<unsigned char> pixels(width * height * 4);
        for (int row = 0; row < height; ++row)
        {
            memcpy(pixels.data() + row * width * 4, static_cast<unsigned char*>(mapped.pData) + row * mapped.RowPitch, width * 4);
        }
        GetContext()->Unmap(staging.Get(), 0);
        return pixels;
    };
    const auto frame = [&](bool wall, bool trace, std::chrono::milliseconds age)
    {
        require(renderer.BeginFrame(width, height), "begin frame failed");
        if (wall)
        {
            DirectX::XMFLOAT4X4 world;
            DirectX::XMStoreFloat4x4(&world, DirectX::XMMatrixTranspose(
                DirectX::XMMatrixScaling(0.4f, 1.0f, 0.2f) * DirectX::XMMatrixTranslation(0, 1, 2)));
            Geometory::SetWorld(world);
            Geometory::SetColor({0.15f, 0.15f, 0.15f, 1});
            Geometory::EnableLight(false);
            Geometory::DrawBox();
        }
        effects.Clear();
        if (trace)
        {
            effects.Add(shot, now);
            effects.Draw(camera, now + age);
        }
        return capture();
    };
    const auto save = [&](const char* name, std::vector<unsigned char> pixels)
    {
        for (std::size_t index = 0; index < pixels.size(); index += 4) { std::swap(pixels[index], pixels[index + 2]); }
        BITMAPFILEHEADER file{};
        file.bfType = 0x4d42;
        file.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        file.bfSize = file.bfOffBits + static_cast<DWORD>(pixels.size());
        BITMAPINFOHEADER bitmap{};
        bitmap.biSize = sizeof(bitmap);
        bitmap.biWidth = width;
        bitmap.biHeight = -height;
        bitmap.biPlanes = 1;
        bitmap.biBitCount = 32;
        std::filesystem::create_directories("Artifacts/Tests/ShotTracePreview");
        std::ofstream output(std::filesystem::path("Artifacts/Tests/ShotTracePreview") / name, std::ios::binary);
        output.write(reinterpret_cast<const char*>(&file), sizeof(file));
        output.write(reinterpret_cast<const char*>(&bitmap), sizeof(bitmap));
        output.write(reinterpret_cast<const char*>(pixels.data()), pixels.size());
        require(output.good(), "preview write failed");
    };
    const auto difference = [&](const auto& first, const auto& second, int left, int right)
    {
        int total = 0;
        for (int y = 150; y < 210; ++y)
        {
            for (int x = left; x < right; ++x)
            {
                for (int color = 0; color < 3; ++color)
                {
                    const int index = (y * width + x) * 4 + color;
                    total += std::abs(int(first[index]) - int(second[index]));
                }
            }
        }
        return total;
    };
    const auto background = frame(false, false, 0ms);
    const auto full = frame(false, true, 0ms);
    const auto faded = frame(false, true, 40ms);
    const auto expired = frame(false, true, 80ms);
    require(difference(full, background, 0, width) > 1000, "ribbon not visible on GPU");
    require(difference(faded, background, 0, width) < difference(full, background, 0, width), "GPU fade missing");
    require(difference(expired, background, 0, width) == 0, "expired trace still rendered");
    save("miss-full.bmp", full);
    save("miss-40ms.bmp", faded);

    const auto wall = frame(true, false, 0ms);
    const auto behind = frame(true, true, 0ms);
    require(difference(behind, wall, 300, 340) == 0, "trace visible through wall");
    require(difference(behind, wall, 230, 280) > 100, "unoccluded trace disappeared");
    save("wall-occlusion.bmp", behind);
    shot.m_origin.z = 1;
    shot.m_endpoint.z = 1;
    const auto inFront = frame(true, true, 0ms);
    require(difference(inFront, wall, 300, 340) > 100, "trace in front of wall was incorrectly hidden");

    shot.m_origin = {-1, 1, 4};
    shot.m_endpoint = {1, 1, 4};
    shot.m_kind = SHOT_HIT_KIND::WORLD;
    save("hit-spark.bmp", frame(false, true, 0ms));
    shot.m_kind = SHOT_HIT_KIND::MISS;
    shot.m_origin = {0, 1, 1};
    shot.m_endpoint = {0, 1, 10};
    const auto endOn = frame(false, true, 0ms);
    require(difference(endOn, background, 0, width) > 100, "end-on origin cross-section invisible");
    save("end-on.bmp", endOn);
    effects.Shutdown();
    renderer.Shutdown();
    std::cout << "PASS GPU: ribbon visible; fade/expiry; wall occlusion; in-front visibility; end-on cap; BMP previews\n";
}
