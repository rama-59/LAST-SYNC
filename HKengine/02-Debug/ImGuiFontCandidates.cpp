#include "ImGuiFontCandidates.h"

#include <cstdlib>
#include <memory>

#include "08-Platform/DataPathResolver.h"

namespace ImGuiFontCandidates
{
    /**
     * @brief 日本語フォントの探索候補を優先順で返します。
     * @return 先頭が最優先の候補パス一覧です。
     */
    std::vector<std::filesystem::path> GetJapaneseFontCandidates()
    {
        std::vector<std::filesystem::path> candidates;
        // 配布版には日本語の標準ウェイトを同梱し、Windowsの言語パックに依存しない。
        candidates.emplace_back(
            DataPathResolver::Resolve("Data/Fonts/NotoSansJP-Regular.otf"));
        candidates.emplace_back(
            DataPathResolver::Resolve("Data/Fonts/NotoSansJP-Regular.ttf"));

        char* windowsDirectoryValue = nullptr;
        std::size_t windowsDirectoryLength = 0;
        if (_dupenv_s(
                &windowsDirectoryValue,
                &windowsDirectoryLength,
                "WINDIR") != 0)
        {
            return candidates;
        }
        const std::unique_ptr<char, decltype(&std::free)> windowsDirectory(
            windowsDirectoryValue,
            &std::free);
        if (!windowsDirectory || *windowsDirectory == '\0')
        {
            return candidates;
        }

        const std::filesystem::path systemFontsDirectory =
            std::filesystem::path(windowsDirectory.get()) / "Fonts";
        candidates.emplace_back(systemFontsDirectory / "meiryo.ttc");
        candidates.emplace_back(systemFontsDirectory / "YuGothM.ttc");
        candidates.emplace_back(systemFontsDirectory / "msgothic.ttc");
        return candidates;
    }

    /**
     * @brief 候補のうち最初に存在するフォントパスを選びます。
     * @param[in] _candidates 優先順に並んだ候補パスです。
     * @param[in] _exists パスの存在判定を行う関数です。テストから差し替えます。
     * @return 見つかったパス、1つも無い場合は空パスです。
     */
    std::filesystem::path SelectFontPath(
        const std::vector<std::filesystem::path>& _candidates,
        const std::function<bool(const std::filesystem::path&)>& _exists)
    {
        if (!_exists)
        {
            return {};
        }

        for (const std::filesystem::path& candidate : _candidates)
        {
            if (_exists(candidate))
            {
                return candidate;
            }
        }
        return {};
    }
}
