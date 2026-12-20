#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <Windows.h>

#include <string>

/** @brief ImGuiバックエンド、フレーム制御、入力捕捉を管理するクラスです。 */
class DebugGuiSystem
{
public:
    /** @brief DebugGuiSystemを破棄します。 */
    ~DebugGuiSystem();
    /** @brief ImGuiバックエンドを初期化します。 @param[in] _hwnd 描画対象のWin32ウィンドウハンドルです。 @return 成功時はtrueです。 */
    bool Initialize(HWND _hwnd);
    /** @brief ImGuiバックエンドを破棄します。 */
    void Shutdown();
    /** @brief ImGuiフレームを開始します。 @param[in] _enableShaderReloadShortcut F6の再読み込み操作を有効にする場合はtrueです。 */
    void BeginFrame(bool _enableShaderReloadShortcut = true);
    /** @brief ImGuiフレームを確定して描画します。 */
    void EndFrame();
    /** @brief Win32メッセージをImGuiへ渡します。 @param[in] _hwnd ウィンドウハンドルです。 @param[in] _message メッセージIDです。 @param[in] _wParam 追加情報です。 @param[in] _lParam 追加情報です。 @param[out] _result 処理結果です。 @return ImGuiが処理した場合はtrueです。 */
    static bool ProcessWindowMessage(HWND _hwnd, UINT _message, WPARAM _wParam, LPARAM _lParam, LRESULT* _result);
    /** @brief 初期化済みかを確認します。 @return 初期化済みならtrueです。 */
    bool IsInitialized() const;
    /** @brief ImGuiがキーボード入力を占有しているかを確認します。 @return 占有中ならtrueです。 */
    bool IsKeyboardCaptured() const;

    /** @brief 読み込み済みシェーダーを再コンパイルして描画側へ反映します。 @return 成功時はtrueです。 */
    static bool ReloadShaders();
    /** @brief 直近のシェーダー再読み込み結果を取得します。 @return 表示用の結果文字列です。 */
    static std::string& GetShaderReloadStatus();

private:
    bool m_isInitialized = false;
    bool m_wasShaderReloadKeyDown = false;
};
