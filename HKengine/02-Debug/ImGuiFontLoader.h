#pragma once

/**
 * @brief ImGuiへ日本語フォントを登録する処理を扱います。
 */
namespace ImGuiFontLoader
{
    /**
     * @brief 現在のImGuiコンテキストへ日本語フォントを登録します。
     * @param[in] _sizePixels ラスタライズするフォントサイズです。
     * @return 登録に成功した場合はtrue、既定フォントへフォールバックした場合はfalseです。
     */
    bool LoadJapaneseFont(float _sizePixels);
}
