#include "ImGuiFontLoader.h"

#include <system_error>

#include "02-Debug/ImGuiFontCandidates.h"
#include "02-Debug/Logger.h"
#include "99-ThirdParty/Include/imgui/imgui.h"

namespace
{
    /**
     * @brief フォントパスをImGuiが受け取るUTF-8文字列へ変換します。
     * @param[in] _fontPath 変換するフォントパスです。
     * @return UTF-8で表現したフォントパスです。
     */
    std::string ToUtf8Path(const std::filesystem::path& _fontPath)
    {
        const std::u8string utf8Path = _fontPath.u8string();
        return std::string(
            reinterpret_cast<const char*>(utf8Path.data()),
            utf8Path.size());
    }
}

namespace ImGuiFontLoader
{
    /**
     * @brief 現在のImGuiコンテキストへ日本語フォントを登録します。
     * @param[in] _sizePixels ラスタライズするフォントサイズです。
     * @return 登録に成功した場合はtrue、既定フォントへフォールバックした場合はfalseです。
     */
    bool LoadJapaneseFont(float _sizePixels)
    {
        ImGuiIO& io = ImGui::GetIO();
        const std::filesystem::path fontPath = ImGuiFontCandidates::SelectFontPath(
            ImGuiFontCandidates::GetJapaneseFontCandidates(),
            [](const std::filesystem::path& _candidate)
            {
                std::error_code errorCode;
                return std::filesystem::is_regular_file(_candidate, errorCode);
            });

        if (!fontPath.empty())
        {
            ImFontConfig fontConfig{};
            fontConfig.FontNo = 0;
            fontConfig.SizePixels = _sizePixels;
            const std::string fontPathString = ToUtf8Path(fontPath);
            if (io.Fonts->AddFontFromFileTTF(
                    fontPathString.c_str(),
                    _sizePixels,
                    &fontConfig) != nullptr)
            {
                return true;
            }
        }

        io.Fonts->AddFontDefault();
        static bool hasLoggedFallbackWarning = false;
        if (!hasLoggedFallbackWarning)
        {
            Logger::Warning(
                "[ImGuiFontLoader] Japanese font not found. Falling back to the default font.");
            hasLoggedFallbackWarning = true;
        }
        return false;
    }
}
