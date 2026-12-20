#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <charconv>
#include <numeric>
#include <string_view>

namespace WindowGridLayout
{
    inline constexpr int MAX_COUNT = 20;

    /** @brief 配置指定「1/4」を読み取ります。
     * @param[in] _value 1始まりの枠番号と総数です。
     * @param[out] _index 成功時に設定する0始まりの枠番号です。
     * @param[out] _count 成功時に設定する総数です。
     * @return 有効な指定ならtrueです。 */
    inline bool TryParse(std::string_view _value, int& _index, int& _count)
    {
        const auto separator = _value.find('/');
        if (separator == std::string_view::npos || separator == 0 || separator + 1 == _value.size())
        {
            return false;
        }
        int slot = 0;
        int count = 0;
        const char* begin = _value.data();
        const char* split = begin + separator;
        const char* end = begin + _value.size();
        const auto slotResult = std::from_chars(begin, split, slot);
        const auto countResult = std::from_chars(split + 1, end, count);
        if (slotResult.ec != std::errc{} || slotResult.ptr != split
            || countResult.ec != std::errc{} || countResult.ptr != end
            || count < 1 || count > MAX_COUNT || slot < 1 || slot > count)
        {
            return false;
        }
        _index = slot - 1;
        _count = count;
        return true;
    }

    /** @brief 枠を含めて作業領域に収まり、描画領域の縦横比を保つ位置を計算します。
     * @param[in] _workArea タスクバーを除いた画面の作業領域です。
     * @param[in] _index 0始まりの枠番号です。左上から行単位で並べます。
     * @param[in] _count 配置するウィンドウの総数です。
     * @param[in] _clientWidth 元の描画領域の幅です。
     * @param[in] _clientHeight 元の描画領域の高さです。
     * @param[in] _frameWidth ウィンドウ枠の左右の幅の合計です。
     * @param[in] _frameHeight タイトルバーと上下の枠の高さの合計です。
     * @param[out] _bounds 成功時に設定する、枠を含む画面上の矩形です。
     * @return 指定した枠へ配置できる場合はtrueです。 */
    inline bool TryCalculate(const RECT& _workArea, int _index, int _count,
        int _clientWidth, int _clientHeight, int _frameWidth, int _frameHeight, RECT& _bounds)
    {
        const int workWidth = _workArea.right - _workArea.left;
        const int workHeight = _workArea.bottom - _workArea.top;
        if (_count < 1 || _count > MAX_COUNT || _index < 0 || _index >= _count
            || workWidth <= 0 || workHeight <= 0 || _clientWidth <= 0 || _clientHeight <= 0
            || _frameWidth < 0 || _frameHeight < 0)
        {
            return false;
        }
        int columns = 1;
        while (columns * columns < _count)
        {
            ++columns;
        }
        const int rows = (_count + columns - 1) / columns;
        const int column = _index % columns;
        const int row = _index / columns;
        const int left = _workArea.left + workWidth * column / columns;
        const int right = _workArea.left + workWidth * (column + 1) / columns;
        const int top = _workArea.top + workHeight * row / rows;
        const int bottom = _workArea.top + workHeight * (row + 1) / rows;
        constexpr int MARGIN = 4;
        const int availableWidth = right - left - _frameWidth - 2 * MARGIN;
        const int availableHeight = bottom - top - _frameHeight - 2 * MARGIN;
        if (availableWidth <= 0 || availableHeight <= 0)
        {
            return false;
        }
        const int divisor = std::gcd(_clientWidth, _clientHeight);
        const int aspectWidth = _clientWidth / divisor;
        const int aspectHeight = _clientHeight / divisor;
        const int widthScale = availableWidth / aspectWidth;
        const int heightScale = availableHeight / aspectHeight;
        const int scale = widthScale < heightScale ? widthScale : heightScale;
        if (scale <= 0)
        {
            return false;
        }
        const int width = aspectWidth * scale + _frameWidth;
        const int height = aspectHeight * scale + _frameHeight;
        _bounds.left = left + (right - left - width) / 2;
        _bounds.top = top + (bottom - top - height) / 2;
        _bounds.right = _bounds.left + width;
        _bounds.bottom = _bounds.top + height;
        return true;
    }
}
