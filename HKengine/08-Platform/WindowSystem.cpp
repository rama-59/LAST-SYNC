#include "WindowSystem.h"

#include "WindowGridLayout.h"

namespace
{
    constexpr const wchar_t* WINDOW_CLASS_NAME = L"HKFrameWorkV2WindowClass";

    /**
     * @brief 前面ウィンドウがこのプロセスのものかを確認します。
     * @return このプロセスのウィンドウが前面なら trueを返します。
     * @note 描画ウィンドウとコンソールのどちらが前面でも入力を受け付けるための判定です。
     */
    bool IsApplicationForeground()
    {
        const HWND foregroundWindow = GetForegroundWindow();

        if (foregroundWindow == nullptr)
        {
            return false;
        }

        DWORD foregroundProcessId = 0;
        GetWindowThreadProcessId(foregroundWindow, &foregroundProcessId);

        return foregroundProcessId == GetCurrentProcessId();
    }

    /**
     * @brief フォアグラウンドロックを回避してウィンドウを前面へ移動します。
     * @param[in] _windowHandle 前面にするウィンドウハンドルです。
     * @note コンソール付き起動ではSetForegroundWindowだけでは前面化に失敗するため、
     *       前面スレッドへ一時的に入力をアタッチしてから要求します。
     */
    void ForceForegroundWindow(HWND _windowHandle)
    {
        const HWND foregroundWindow = GetForegroundWindow();
        const DWORD currentThreadId = GetCurrentThreadId();
        const DWORD foregroundThreadId =
            GetWindowThreadProcessId(foregroundWindow, nullptr);
        const bool needsAttach =
            foregroundThreadId != 0 && foregroundThreadId != currentThreadId;

        if (needsAttach)
        {
            AttachThreadInput(foregroundThreadId, currentThreadId, TRUE);
        }

        BringWindowToTop(_windowHandle);
        SetForegroundWindow(_windowHandle);
        SetActiveWindow(_windowHandle);
        SetFocus(_windowHandle);

        if (needsAttach)
        {
            AttachThreadInput(foregroundThreadId, currentThreadId, FALSE);
        }
    }
}

namespace
{
    /** @brief 表示前のウィンドウを分割枠へ配置します。
     * @param[in] _window 配置するウィンドウです。
     * @param[in] _desc 枠番号と縦横比の設定です。
     * @return 配置できた場合はtrueです。 */
    bool ApplyWindowTile(HWND _window, const WindowCreateDesc& _desc)
    {
        RECT workArea{};
        RECT windowRect{};
        RECT clientRect{};
        if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0)
            || !GetWindowRect(_window, &windowRect) || !GetClientRect(_window, &clientRect))
        {
            return false;
        }
        // 呼び出し元はDPI-awareにし、主画面の物理座標で配置します。枠寸法は実HWNDから取得します。
        const int frameWidth = windowRect.right - windowRect.left - clientRect.right;
        const int frameHeight = windowRect.bottom - windowRect.top - clientRect.bottom;
        RECT bounds{};
        if (!WindowGridLayout::TryCalculate(workArea, _desc.m_gridIndex, _desc.m_gridCount,
            _desc.m_width, _desc.m_height, frameWidth, frameHeight, bounds))
        {
            return false;
        }
        return SetWindowPos(_window, nullptr, bounds.left, bounds.top,
            bounds.right - bounds.left, bounds.bottom - bounds.top, SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
    }
}

WindowSystem::~WindowSystem()
{
    Shutdown();
}

/** @brief サイズまたは分割枠を指定して初期化します。 @param[in] _desc 生成設定です。 @return 成功時はtrueです。 */
bool WindowSystem::Initialize(const WindowCreateDesc& _desc)
{
    if (m_isInitialized)
    {
        return true;
    }

    if (_desc.m_width <= 0 || _desc.m_height <= 0)
    {
        return false;
    }

    m_instanceHandle = GetModuleHandleW(nullptr);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(WNDCLASSEXW);
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = m_instanceHandle;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    windowClass.lpszClassName = WINDOW_CLASS_NAME;

    const ATOM classAtom = RegisterClassExW(&windowClass);
    if (classAtom == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        return false;
    }

    RECT windowRect{};
    windowRect.right = _desc.m_width;
    windowRect.bottom = _desc.m_height;

    if (!AdjustWindowRect(&windowRect, WS_OVERLAPPEDWINDOW, FALSE))
    {
        return false;
    }

    const int windowWidth = windowRect.right - windowRect.left;
    const int windowHeight = windowRect.bottom - windowRect.top;

    m_windowHandle = CreateWindowExW(
        0,
        WINDOW_CLASS_NAME,
        _desc.m_title,
        WS_OVERLAPPEDWINDOW,
        _desc.m_gridCount == 0 ? CW_USEDEFAULT : 0,
        _desc.m_gridCount == 0 ? CW_USEDEFAULT : 0,
        windowWidth,
        windowHeight,
        nullptr,
        nullptr,
        m_instanceHandle,
        this
    );

    if (m_windowHandle == nullptr)
    {
        return false;
    }

    RECT actualClient{};
    if ((_desc.m_gridCount != 0 && !ApplyWindowTile(m_windowHandle, _desc))
        || !GetClientRect(m_windowHandle, &actualClient))
    {
        Shutdown();
        return false;
    }
    m_clientWidth = actualClient.right;
    m_clientHeight = actualClient.bottom;
    m_shouldClose = false;
    m_isInitialized = true;

    ShowWindow(m_windowHandle, SW_SHOW);
    UpdateWindow(m_windowHandle);

    // コンソール付き実行でも、起動直後のキーボード入力先を描画ウィンドウにします。
    ForceForegroundWindow(m_windowHandle);

    return true;
}

void WindowSystem::Shutdown()
{
    SetCursorVisible(true);

    if (m_windowHandle != nullptr)
    {
        DestroyWindow(m_windowHandle);
        m_windowHandle = nullptr;
    }

    m_clientWidth = 0;
    m_clientHeight = 0;
    m_shouldClose = false;
    m_isInitialized = false;
}

bool WindowSystem::ProcessMessages()
{
    MSG message{};

    m_keyboard.Update();

    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
    {
        if (message.message == WM_QUIT)
        {
            m_shouldClose = true;
            return false;
        }

        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    SyncKeyboardState();

    return !m_shouldClose;
}

/**
 * @brief 実際のキー押下状態をKeyboardInputへ取り込みます。
 * @note ウィンドウメッセージだけに頼ると、コンソール付き実行でキーがコンソール側へ
 *       流れたときに一切入力を取れません。このプロセスが前面のときは実キー状態を正とします。
 *       前面でないときは何もせず、WM_KILLFOCUSでクリアされた状態をそのまま保ちます。
 */
void WindowSystem::SyncKeyboardState()
{
    if (m_windowHandle == nullptr || !IsApplicationForeground())
    {
        return;
    }

    for (std::size_t virtualKey = 0; virtualKey < KeyboardInput::KEY_COUNT; ++virtualKey)
    {
        if ((GetAsyncKeyState(static_cast<int>(virtualKey)) & 0x8000) != 0)
        {
            m_keyboard.OnKeyDown(virtualKey);
        }
        else
        {
            m_keyboard.OnKeyUp(virtualKey);
        }
    }
}

bool WindowSystem::IsInitialized() const
{
    return m_isInitialized;
}

HWND WindowSystem::GetNativeHandle() const
{
    return m_windowHandle;
}

int WindowSystem::GetClientWidth() const
{
    return m_clientWidth;
}

int WindowSystem::GetClientHeight() const
{
    return m_clientHeight;
}

const KeyboardInput& WindowSystem::GetKeyboard() const
{
    return m_keyboard;
}

// マウスカーソルのクライアント座標を取得する関数
bool WindowSystem::GetCursorPosition(int& _cursorX, int& _cursorY) const
{
    if (m_windowHandle == nullptr || !IsApplicationForeground())
    {
        return false;
    }

    POINT cursorPosition{};
    if (!GetCursorPos(&cursorPosition))
    {
        return false;
    }
    if (!ScreenToClient(m_windowHandle, &cursorPosition))
    {
        return false;
    }

    _cursorX = cursorPosition.x;
    _cursorY = cursorPosition.y;
    return true;
}

/**
 * @brief マウスカーソルをクライアント座標へ移動する関数です。
 * @param[in] _cursorX 移動先のX座標です。
 * @param[in] _cursorY 移動先のY座標です。
 * @return 移動できた場合はtrueを返します。
 */
bool WindowSystem::SetCursorPosition(int _cursorX, int _cursorY) const
{
    if (m_windowHandle == nullptr || !IsApplicationForeground())
    {
        return false;
    }

    POINT cursorPosition{ _cursorX, _cursorY };
    if (!ClientToScreen(m_windowHandle, &cursorPosition))
    {
        return false;
    }
    return ::SetCursorPos(cursorPosition.x, cursorPosition.y) != FALSE;
}

/**
 * @brief マウスカーソルの表示状態を変更する関数です。
 * @param[in] _isVisible 表示する場合はtrueです。
 */
void WindowSystem::SetCursorVisible(bool _isVisible)
{
    if (m_isCursorVisible == _isVisible)
    {
        return;
    }

    if (_isVisible)
    {
        while (::ShowCursor(TRUE) < 0)
        {}
    }
    else
    {
        while (::ShowCursor(FALSE) >= 0)
        {}
    }

    m_isCursorVisible = _isVisible;
}

void WindowSystem::SetMessageHandler(WindowMessageHandlerFunc _handler)
{
    m_messageHandler = _handler;
}

LRESULT CALLBACK WindowSystem::WindowProc(HWND _hwnd, UINT _message, WPARAM _wParam, LPARAM _lParam)
{
    WindowSystem* windowSystem = nullptr;

    if (_message == WM_NCCREATE)
    {
        const CREATESTRUCTW* createStruct = reinterpret_cast<CREATESTRUCTW*>(_lParam);
        windowSystem = static_cast<WindowSystem*>(createStruct->lpCreateParams);
        windowSystem->m_windowHandle = _hwnd;

        SetWindowLongPtrW(_hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(windowSystem));
    }
    else
    {
        windowSystem = reinterpret_cast<WindowSystem*>(GetWindowLongPtrW(_hwnd, GWLP_USERDATA));
    }

    if (windowSystem != nullptr)
    {
        return windowSystem->HandleMessage(_message, _wParam, _lParam);
    }

    return DefWindowProcW(_hwnd, _message, _wParam, _lParam);
}

LRESULT WindowSystem::HandleMessage(UINT _message, WPARAM _wParam, LPARAM _lParam)
{
    if (m_messageHandler != nullptr)
    {
        LRESULT result = 0;

        if (m_messageHandler(m_windowHandle, _message, _wParam, _lParam, &result))
        {
            return result;
        }
    }

    switch (_message)
    {
    case WM_SIZE:
        m_clientWidth = LOWORD(_lParam);
        m_clientHeight = HIWORD(_lParam);
        return 0;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        m_keyboard.OnKeyDown(static_cast<std::size_t>(_wParam));
        break;

    case WM_KEYUP:
    case WM_SYSKEYUP:
        m_keyboard.OnKeyUp(static_cast<std::size_t>(_wParam));
        break;

    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        // フォーカスの出入りではWM_KEYUPが届かないため、押しっぱなしを防ぎます。
        m_keyboard.ClearAll();
        break;

    case WM_CLOSE:
        m_shouldClose = true;
        DestroyWindow(m_windowHandle);
        return 0;

    case WM_DESTROY:
        m_windowHandle = nullptr;
        m_shouldClose = true;
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(m_windowHandle, _message, _wParam, _lParam);
}
