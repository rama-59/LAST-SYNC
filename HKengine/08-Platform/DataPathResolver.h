#pragma once

#include <filesystem>

/**
 * @brief 実行ファイルごとに異なる作業ディレクトリを吸収して共有Dataパスを解決します。
 */
namespace DataPathResolver
{
    /**
     * @brief 相対Dataパスをexe同梱Data、次にリポジトリ直下の順で解決します。
     * @param[in] _filePath 解決するファイルパスです。
     * @return 絶対パス、またはどちらの基準も発見できない場合は入力パスを返します。
     */
    std::filesystem::path Resolve(const std::filesystem::path& _filePath);
}

