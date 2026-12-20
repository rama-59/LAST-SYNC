#include "KeyboardInput.h"

// 前フレームで発生した押下・解放イベントをクリアする関数
void KeyboardInput::Update()
{
    m_pressedKeys.fill(false);
}

// キー押下を記録する関数
void KeyboardInput::OnKeyDown(std::size_t _virtualKey)
{
    if (_virtualKey >= KEY_COUNT)
    {
        return;
    }

    if (!m_currentKeys[_virtualKey])
    {
        m_pressedKeys[_virtualKey] = true;
    }

    m_currentKeys[_virtualKey] = true;
}

// キーが離されたことを記録する関数
void KeyboardInput::OnKeyUp(std::size_t _virtualKey)
{
    if (_virtualKey >= KEY_COUNT)
    {
        return;
    }

    m_currentKeys[_virtualKey] = false;
}

// すべてのキーを押していない状態にする関数
void KeyboardInput::ClearAll()
{
    m_currentKeys.fill(false);
    m_pressedKeys.fill(false);
}

// キーが押されているかを確認する関数
bool KeyboardInput::IsDown(std::size_t _virtualKey) const
{
    if (_virtualKey >= KEY_COUNT)
    {
        return false;
    }

    return m_currentKeys[_virtualKey];
}

// キーが押された瞬間かを確認する関数
bool KeyboardInput::IsPressed(std::size_t _virtualKey) const
{
    if (_virtualKey >= KEY_COUNT)
    {
        return false;
    }

    return m_pressedKeys[_virtualKey];
}

// 2つのキーを入力値へ変換する関数
float KeyboardInput::GetAxis(std::size_t _negativeKey, std::size_t _positiveKey) const
{
    const bool isNegativeDown = IsDown(_negativeKey) || IsPressed(_negativeKey);
    const bool isPositiveDown = IsDown(_positiveKey) || IsPressed(_positiveKey);

    // 同時押しと未入力は、どちらも方向なしとして扱います。
    if (isNegativeDown == isPositiveDown)
    {
        return 0.0f;
    }

    if (isPositiveDown)
    {
        return 1.0f;
    }
    return -1.0f;
}
