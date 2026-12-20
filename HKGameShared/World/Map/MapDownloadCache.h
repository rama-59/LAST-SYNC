#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace MapDownloadCache
{
inline constexpr std::size_t MAX_BYTES = 256 * 1024;
inline constexpr std::size_t MAX_OBJECTS = 1024;
struct Manifest
{
    std::string name, sha256;
    std::uint32_t size = 0;
    std::uint64_t fingerprint = 0;
    std::vector<std::string> models;
};
// 入力バイト列から小文字64桁のSHA-256を計算します。
std::string Hash(std::string_view bytes);
// 実行環境のDataに対応する専用キャッシュディレクトリを返します。
std::filesystem::path Directory();
// In: マニフェスト。Out: エラー。モデルはローカル存在確認だけを行います。
bool ValidateManifest(const Manifest& manifest, std::string& error);
// In: 検証前データと期待値。Out: 確定パス/エラー。既存のマップを上書きしません。
bool Commit(std::string_view bytes, const Manifest& manifest, std::string& path, std::string& error,
            const std::filesystem::path& directory = Directory());
// In: 期待指紋。毎回ハッシュ・パース・モデル・体格を検証し、一致するキャッシュを返します。
std::string Find(std::uint64_t fingerprint, const std::filesystem::path& directory = Directory());
}
