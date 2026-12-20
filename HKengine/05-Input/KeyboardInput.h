#pragma once

#include <array>
#include <cstddef>

/**
 * @brief ウィンドウメッセージから取得したキーボードの押下状態を保持するクラスです。
 */
class KeyboardInput
{
public:
    static constexpr std::size_t KEY_COUNT = 256; //!< 保持する仮想キーコードの数です。

public:
    /**
     * @brief KeyboardInputを生成します。
     */
    KeyboardInput() = default;

    /**
     * @brief KeyboardInputを破棄します。
     */
    ~KeyboardInput() = default;

    /**
     * @brief 前フレームで発生した押下・解放イベントをクリアします。
     * @note ウィンドウメッセージを処理する直前に1フレームへ1回呼び出します。
     */
    void Update();

    /**
     * @brief キーが押されたことを記録します。
     * @param[in] _virtualKey 仮想キーコードです。
     */
    void OnKeyDown(std::size_t _virtualKey);

    /**
     * @brief キーが離されたことを記録します。
     * @param[in] _virtualKey 仮想キーコードです。
     */
    void OnKeyUp(std::size_t _virtualKey);

    /**
     * @brief すべてのキーを押していない状態にします。
     * @note ウィンドウがフォーカスを失ったときに呼び出し、キーの押しっぱなしを防ぎます。
     */
    void ClearAll();

    /**
     * @brief キーが押されているかを確認します。
     * @param[in] _virtualKey 仮想キーコードです。
     * @return 押されている場合はtrueを返します。
     */
    bool IsDown(std::size_t _virtualKey) const;

    /**
     * @brief キーが押された瞬間かを確認します。
     * @param[in] _virtualKey 仮想キーコードです。
     * @return このフレームで押された場合はtrueを返します。
     */
    bool IsPressed(std::size_t _virtualKey) const;

    /**
     * @brief 2つのキーの押下状態またはこのフレームの押下イベントを-1、0、1の入力値へ変換します。
     * @param[in] _negativeKey 負方向の仮想キーコードです。
     * @param[in] _positiveKey 正方向の仮想キーコードです。
     * @return 正方向のみ押下で1.0、負方向のみ押下で-1.0、それ以外は0.0を返します。
     */
    float GetAxis(std::size_t _negativeKey, std::size_t _positiveKey) const;

private:
    std::array<bool, KEY_COUNT> m_currentKeys{}; //!< 現在フレームの押下状態です。
    std::array<bool, KEY_COUNT> m_pressedKeys{}; //!< このフレームで発生した押下イベントです。
};
