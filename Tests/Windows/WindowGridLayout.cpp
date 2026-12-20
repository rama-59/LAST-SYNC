#include "HKengine/08-Platform/WindowGridLayout.h"
#include "HKengine/08-Platform/WindowSystem.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

namespace
{
    int checks = 0;

    /** @brief Releaseでも検証します。 @param[in] _condition 成功条件です。 @param[in] _label 検証名です。 */
    void Check(bool _condition, const char* _label)
    {
        ++checks;
        if (!_condition)
        {
            std::cerr << "FAIL: " << _label << '\n';
            std::exit(1);
        }
    }

    /** @brief 二つの矩形の重なりを確認します。 @param[in] _a 一つ目の矩形です。 @param[in] _b 二つ目の矩形です。 @return 重なる場合はtrueです。 */
    bool Overlaps(const RECT& _a, const RECT& _b)
    {
        return _a.left < _b.right && _b.left < _a.right && _a.top < _b.bottom && _b.top < _a.bottom;
    }

    /** @brief 包含と16:9を検証します。 @param[in] _bounds ウィンドウ全体です。 @param[in] _work 作業領域です。 @param[in] _frameWidth 枠の幅です。 @param[in] _frameHeight 枠の高さです。 */
    void CheckBounds(const RECT& _bounds, const RECT& _work, int _frameWidth, int _frameHeight)
    {
        Check(_bounds.left >= _work.left && _bounds.top >= _work.top
            && _bounds.right <= _work.right && _bounds.bottom <= _work.bottom, "inside work area");
        const int width = _bounds.right - _bounds.left - _frameWidth;
        const int height = _bounds.bottom - _bounds.top - _frameHeight;
        Check(width > 0 && height > 0 && width * 9 == height * 16, "positive 16:9 client area");
    }
}

/** @brief 引数解析、異なる画面条件、実Win32ウィンドウの2x2配置を検証します。 @return 成功時は0です。 */
int main()
{
    int index = -1;
    int count = -1;
    Check(WindowGridLayout::TryParse("1/4", index, count) && index == 0 && count == 4, "first slot");
    Check(WindowGridLayout::TryParse("20/20", index, count) && index == 19 && count == 20, "last slot");
    for (std::string_view invalid : { "", "1", "/4", "1/", "0/4", "5/4", "1/0", "1/21",
        "-1/4", "1/-4", "+1/4", "1/4junk", "1/4/2", " 1/4", "1/4 ", "999999999999999/4" })
    {
        index = -1;
        count = -1;
        Check(!WindowGridLayout::TryParse(invalid, index, count), "reject invalid tile argument");
        Check(index == -1 && count == -1, "failed parse leaves outputs unchanged");
    }
    for (const RECT work : { RECT{ 0, 0, 1920, 1040 }, RECT{ 0, 0, 1366, 728 },
        RECT{ 40, 50, 1961, 1091 }, RECT{ -1920, -100, 0, 940 }, RECT{ 0, 0, 3840, 2080 } })
    {
        for (int total = 1; total <= WindowGridLayout::MAX_COUNT; ++total)
        {
            std::vector<RECT> bounds;
            for (int slot = 0; slot < total; ++slot)
            {
                RECT result{};
                Check(WindowGridLayout::TryCalculate(work, slot, total, 1280, 720, 16, 39, result), "calculate tile");
                CheckBounds(result, work, 16, 39);
                for (const auto& previous : bounds)
                {
                    Check(!Overlaps(result, previous), "tiles do not overlap");
                }
                bounds.push_back(result);
            }
            if (total == 4)
            {
                Check(bounds[0].right <= bounds[1].left && bounds[2].right <= bounds[3].left, "2x2 columns");
                Check(bounds[0].bottom <= bounds[2].top && bounds[1].bottom <= bounds[3].top, "2x2 rows");
            }
        }
    }
    RECT result{};
    const RECT work{ 0, 0, 1920, 1040 };
    Check(!WindowGridLayout::TryCalculate(work, -1, 4, 1280, 720, 16, 39, result), "negative index");
    Check(!WindowGridLayout::TryCalculate(work, 4, 4, 1280, 720, 16, 39, result), "index outside grid");
    Check(!WindowGridLayout::TryCalculate(work, 0, 0, 1280, 720, 16, 39, result), "empty grid");
    Check(!WindowGridLayout::TryCalculate({ 0, 0, 10, 10 }, 0, 4, 1280, 720, 16, 39, result), "work area too small");

    Check(IsProcessDPIAware() || SetProcessDPIAware(), "enable primary-screen DPI awareness");
    RECT actualWork{};
    Check(SystemParametersInfoW(SPI_GETWORKAREA, 0, &actualWork, 0) != FALSE, "read actual work area");
    std::array<WindowSystem, 4> windows;
    std::array<RECT, 4> actualBounds{};
    for (int slot = 0; slot < 4; ++slot)
    {
        WindowCreateDesc desc;
        desc.m_gridIndex = slot;
        desc.m_gridCount = 4;
        Check(windows[slot].Initialize(desc), "create actual tiled window");
        RECT client{};
        Check(GetWindowRect(windows[slot].GetNativeHandle(), &actualBounds[slot]) != FALSE, "read actual window bounds");
        Check(GetClientRect(windows[slot].GetNativeHandle(), &client) != FALSE, "read actual client bounds");
        CheckBounds(actualBounds[slot], actualWork,
            actualBounds[slot].right - actualBounds[slot].left - client.right,
            actualBounds[slot].bottom - actualBounds[slot].top - client.bottom);
        Check(windows[slot].GetClientWidth() == client.right && windows[slot].GetClientHeight() == client.bottom,
            "render dimensions match the actual client area");
        for (int previous = 0; previous < slot; ++previous)
        {
            Check(!Overlaps(actualBounds[slot], actualBounds[previous]), "actual windows do not overlap");
        }
        std::cout << "Tile " << slot + 1 << ": (" << actualBounds[slot].left << ',' << actualBounds[slot].top
            << ") client=" << client.right << 'x' << client.bottom << '\n';
    }
    Check(actualBounds[0].right <= actualBounds[1].left && actualBounds[0].bottom <= actualBounds[2].top, "actual 2x2 order");
    std::cout << "PASS: " << checks << " window layout checks.\n";
}
