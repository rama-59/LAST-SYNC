#pragma once

#include <filesystem>
#include <functional>
#include <vector>

/**
 * @brief ImGuiで使用する日本語フォント候補を扱います。
 */
namespace ImGuiFontCandidates
{
    /**
     * @brief 日本語フォントの探索候補を優先順で返します。
     * @return 先頭が最優先の候補パス一覧です。
     */
    std::vector<std::filesystem::path> GetJapaneseFontCandidates();

    /**
     * @brief 候補のうち最初に存在するフォントパスを選びます。
     * @param[in] _candidates 優先順に並んだ候補パスです。
     * @param[in] _exists パスの存在判定を行う関数です。テストから差し替えます。
     * @return 見つかったパス、1つも無い場合は空パスです。
     */
    std::filesystem::path SelectFontPath(
        const std::vector<std::filesystem::path>& _candidates,
        const std::function<bool(const std::filesystem::path&)>& _exists);
}
