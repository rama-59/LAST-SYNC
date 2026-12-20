#include "DebugGuiSystem.h"

#include "02-Debug/ImGuiFontLoader.h"
#include "02-Debug/Logger.h"
#include "10-Resource/ShaderLibrary.h"
#include "13-Render/Core/DirectX.h"
#include "13-Render/Core/Geometory.h"
#include "13-Render/Core/ModelShader.h"
#include "99-ThirdParty/Include/imgui/backends/imgui_impl_dx11.h"
#include "99-ThirdParty/Include/imgui/backends/imgui_impl_win32.h"
#include "99-ThirdParty/Include/imgui/imgui.h"

namespace
{
constexpr float JAPANESE_FONT_SIZE_PIXELS = 18.0f;
}
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND _hwnd, UINT _message, WPARAM _wParam,
                                                             LPARAM _lParam);

/** @brief ImGuiを安全に終了します。 */
DebugGuiSystem::~DebugGuiSystem()
{
    Shutdown();
}

/** @brief ImGui描画で使うWin32およびDirectX 11バックエンドを初期化します。 */
bool DebugGuiSystem::Initialize(HWND _hwnd)
{
    if (m_isInitialized)
    {
        return true;
    }
    if (_hwnd == nullptr)
    {
        return false;
    }
    if (GetDevice() == nullptr || GetContext() == nullptr)
    {
        Logger::Error("[DebugGuiSystem] Render device is not initialized.");
        return false;
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable |
                      ImGuiConfigFlags_ViewportsEnable;
    io.IniFilename = nullptr;
    ImGuiFontLoader::LoadJapaneseFont(JAPANESE_FONT_SIZE_PIXELS);
    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(16.0f, 16.0f);
    style.FramePadding = ImVec2(8.0f, 6.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.CellPadding = ImVec2(8.0f, 5.0f);
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    // マルチビューポートは上で必ず有効にするため、OSウィンドウと見た目をそろえます。
    style.WindowRounding = 0.0f;
    style.Colors[ImGuiCol_WindowBg].w = 1.0f;
    bool areBackendsInitialized = ImGui_ImplWin32_Init(_hwnd);
    if (areBackendsInitialized)
    {
        areBackendsInitialized = ImGui_ImplDX11_Init(GetDevice(), GetContext());
    }
    if (!areBackendsInitialized)
    {
        Shutdown();
        return false;
    }
    m_isInitialized = true;
    return true;
}

/** @brief 初期化済みのImGuiバックエンドを終了します。 */
void DebugGuiSystem::Shutdown()
{
    if (ImGui::GetCurrentContext() != nullptr)
    {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    m_isInitialized = false;
}

/** @brief アプリケーション固有パネルを描画するためのImGuiフレームを開始します。 */
void DebugGuiSystem::BeginFrame(bool _enableShaderReloadShortcut)
{
    if (!m_isInitialized)
    {
        return;
    }
#ifdef _DEBUG
    const bool isShaderReloadKeyDown = _enableShaderReloadShortcut && (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
    if (isShaderReloadKeyDown && !m_wasShaderReloadKeyDown)
    {
        // 押し続けている間は再実行せず、押した瞬間だけ再読み込みします。
        ReloadShaders();
    }
    m_wasShaderReloadKeyDown = isShaderReloadKeyDown;
#endif
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
}

/** @brief 読み込み済みシェーダーを再コンパイルして描画側へ反映します。 */
bool DebugGuiSystem::ReloadShaders()
{
    std::string &shaderReloadStatus = GetShaderReloadStatus();
    if (!ShaderLibrary::ReloadAll())
    {
        shaderReloadStatus = "シェーダー再読み込み失敗: " + ShaderLibrary::GetLastError();
        Logger::Error("[DebugGuiSystem] " + shaderReloadStatus);
        return false;
    }
    bool areShadersReloaded = ModelShader::Reload();
    if (areShadersReloaded)
    {
        areShadersReloaded = Geometory::ReloadShaders();
    }
    if (!areShadersReloaded)
    {
        shaderReloadStatus = "シェーダー再読み込み結果の反映に失敗しました。";
        Logger::Error("[DebugGuiSystem] " + shaderReloadStatus);
        return false;
    }
    shaderReloadStatus = "シェーダーを再読み込みしました。";
    Logger::Info("[DebugGuiSystem] " + shaderReloadStatus);
    return true;
}

/** @brief 直近のシェーダー再読み込み結果を返します。 */
std::string &DebugGuiSystem::GetShaderReloadStatus()
{
    static std::string shaderReloadStatus;
    return shaderReloadStatus;
}

/** @brief ImGuiフレームを描画ターゲットへ確定します。 */
void DebugGuiSystem::EndFrame()
{
    if (!m_isInitialized)
    {
        return;
    }
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
    {
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
    }
}

/** @brief Win32入力をImGuiバックエンドへ転送します。 */
bool DebugGuiSystem::ProcessWindowMessage(HWND _hwnd, UINT _message, WPARAM _wParam, LPARAM _lParam,
                                          LRESULT *_result)
{
    const LRESULT handledResult = ImGui_ImplWin32_WndProcHandler(_hwnd, _message, _wParam, _lParam);
    if (handledResult == 0)
    {
        return false;
    }
    if (_result != nullptr)
    {
        *_result = handledResult;
    }
    return true;
}

/** @brief ImGuiバックエンドが初期化済みか返します。 */
bool DebugGuiSystem::IsInitialized() const
{
    return m_isInitialized;
}
/** @brief ImGuiがアプリケーションのキーボード入力を占有しているか返します。 */
bool DebugGuiSystem::IsKeyboardCaptured() const
{
    if (!m_isInitialized || ImGui::GetCurrentContext() == nullptr)
    {
        return false;
    }
    const ImGuiIO &imguiIo = ImGui::GetIO();
    return imguiIo.WantCaptureKeyboard || imguiIo.WantTextInput;
}
