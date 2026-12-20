#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <Windows.h>

#include "05-Input/KeyboardInput.h"

using WindowMessageHandlerFunc = bool (*)(HWND _hwnd, UINT _message, WPARAM _wParam, LPARAM _lParam, LRESULT* _result);

/**
 * @brief Win32ウィンドウ生成設定です。
 */
struct WindowCreateDesc
{
    const wchar_t* m_title = L"HKFrameWorkV2"; //!< ウィンドウタイトルです。
    int m_width = 1280; //!< クライアント領域の幅です。
    int m_height = 720; //!< クライアント領域の高さです。
    int m_gridIndex = 0; //!< 自動配置する枠の番号です。0始まりです。
    int m_gridCount = 0; //!< 自動配置の総数です。0なら通常起動です。分割時はDPI-awareで呼び出します。
};

/**
 * @brief Win32ウィンドウとメッセージ処理を管理するクラスです。
 */
class WindowSystem
{
public:
    /**
     * @brief WindowSystemを生成します。
     */
    WindowSystem() = default;

    /**
     * @brief WindowSystemを破棄します。
     */
    ~WindowSystem();

    /**
     * @brief ウィンドウを初期化します。
     * @param[in] _desc ウィンドウ生成設定です。
     * @return 初期化に成功した場合はtrueを返します。
     */
    bool Initialize(const WindowCreateDesc& _desc);

    /**
     * @brief ウィンドウを破棄します。
     */
    void Shutdown();

    /**
     * @brief Win32メッセージを処理します。
     * @return 実行継続可能ならtrue、終了要求があればfalseを返します。
     */
    bool ProcessMessages();

    /**
     * @brief ウィンドウが初期化済みかを確認します。
     * @return 初期化済みならtrueを返します。
     */
    bool IsInitialized() const;

    /**
     * @brief Win32ウィンドウハンドルを取得します。
     * @return ウィンドウハンドルを返します。
     */
    HWND GetNativeHandle() const;

    /**
     * @brief クライアント領域の幅を取得します。
     * @return クライアント領域の幅を返します。
     */
    int GetClientWidth() const;

    /**
     * @brief クライアント領域の高さを取得します。
     * @return クライアント領域の高さを返します。
     */
    int GetClientHeight() const;

    /**
     * @brief このウィンドウが受け取ったキーボード入力を取得します。
     * @return KeyboardInputへの読み取り専用参照を返します。
     */
    const KeyboardInput& GetKeyboard() const;

    /**
     * @brief マウスカーソルのクライアント座標を取得します。
     * @param[out] _cursorX クライアント領域内のX座標です。
     * @param[out] _cursorY クライアント領域内のY座標です。
     * @return 座標を取得できた場合はtrueを返します。
     */
    bool GetCursorPosition(int& _cursorX, int& _cursorY) const;

    /**
     * @brief マウスカーソルをクライアント座標へ移動します。
     * @param[in] _cursorX 移動先のX座標です。
     * @param[in] _cursorY 移動先のY座標です。
     * @return 移動できた場合はtrueを返します。
     */
    bool SetCursorPosition(int _cursorX, int _cursorY) const;

    /**
     * @brief マウスカーソルの表示状態を変更します。
     * @param[in] _isVisible 表示する場合はtrueです。
     */
    void SetCursorVisible(bool _isVisible);

    /**
     * @brief Win32メッセージを外部システムへ渡すハンドラを設定します。
     * @param[in] _handler メッセージハンドラです。解除する場合はnullptrを指定します。
     */
    void SetMessageHandler(WindowMessageHandlerFunc _handler);

private:
    /**
     * @brief Win32ウィンドウプロシージャです。
     * @param[in] _hwnd ウィンドウハンドルです。
     * @param[in] _message メッセージIDです。
     * @param[in] _wParam メッセージの追加情報です。
     * @param[in] _lParam メッセージの追加情報です。
     * @return メッセージ処理結果を返します。
     */
    static LRESULT CALLBACK WindowProc(HWND _hwnd, UINT _message, WPARAM _wParam, LPARAM _lParam);

    /**
     * @brief インスタンスに紐づいたメッセージを処理します。
     * @param[in] _message メッセージIDです。
     * @param[in] _wParam メッセージの追加情報です。
     * @param[in] _lParam メッセージの追加情報です。
     * @return メッセージ処理結果を返します。
     */
    LRESULT HandleMessage(UINT _message, WPARAM _wParam, LPARAM _lParam);

    /**
     * @brief 実際のキー押下状態をKeyboardInputへ取り込みます。
     */
    void SyncKeyboardState();

private:
    HINSTANCE m_instanceHandle = nullptr;
    HWND m_windowHandle = nullptr;

    int m_clientWidth = 0;
    int m_clientHeight = 0;

    WindowMessageHandlerFunc m_messageHandler = nullptr;
    KeyboardInput m_keyboard; //!< このウィンドウが受け取ったキーボード入力です。

    bool m_isInitialized = false;
    bool m_shouldClose = false;
    bool m_isCursorVisible = true; //!< マウスカーソルを表示中の場合はtrueです。
};
