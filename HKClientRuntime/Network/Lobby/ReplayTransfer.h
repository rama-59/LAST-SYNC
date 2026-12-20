#pragma once

#include "01-Core/UserId.h"
#include "HKGameShared/World/Map/MapDownloadCache.h"
#include <filesystem>
#include <fstream>
#include <string>

/** @brief ワーカースレッド内のリプレイ取得状態と一時ファイルを所有します。 */
struct ReplayTransfer
{
    static constexpr std::uint32_t MAX_BYTES = 64 * 1024 * 1024;
    static constexpr std::uint32_t CHUNK_BYTES = 60 * 1024;
    std::string matchId, token, payload, sha256, bytes;
    std::uint32_t size = 0;
    std::filesystem::path path;

    /** @brief ダウンロードした一時ファイルを解放します。 */
    ~ReplayTransfer() { Reset(); }

    /** @brief 次の取得開始時または終了時に、この転送が所有する一時ファイルを削除します。 */
    void Reset()
    {
        std::error_code error;
        if (!path.empty())
        {
            std::filesystem::remove(path, error);
        }
        path.clear();
        matchId.clear();
        token.clear();
        payload.clear();
        sha256.clear();
        bytes.clear();
        size = 0;
    }

    /** @brief 保存済み閲覧資格を検証します。 @param[in] value 試合IDと32桁の閲覧資格です。 @return 有効ならtrueです。 */
    bool Begin(const std::string& value)
    {
        Reset();
        const auto separator = value.find(' ');
        if (separator == std::string::npos || separator == 0 || separator > 64)
        {
            return false;
        }
        matchId = value.substr(0, separator);
        token = value.substr(separator + 1);
        if (matchId.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != std::string::npos ||
            token.size() != 32 || token.find_first_not_of("0123456789abcdef") != std::string::npos ||
            token == std::string(32, '0'))
        {
            Reset();
            return false;
        }
        payload = value;
        return true;
    }

    /** @brief 完全取得したデータのハッシュを照合し一時保存します。 @param[out] error 表示用の失敗理由です。 @return 成功ならtrueです。 */
    bool Commit(std::string& error)
    {
        if (bytes.size() != size || MapDownloadCache::Hash(bytes) != sha256)
        {
            error = "Replay integrity check failed.";
            return false;
        }
        const auto identity = UserIdUtility::Create();
        std::error_code fileError;
        const auto directory = std::filesystem::temp_directory_path(fileError);
        if (fileError || !UserIdUtility::IsValid(identity))
        {
            error = "Could not create replay temporary file.";
            return false;
        }
        path = directory / ("HKReplay-" + UserIdUtility::ToString(identity) + ".hkreplay");
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();
        if (!output)
        {
            error = "Could not save replay temporary file.";
            return false;
        }
        bytes.clear();
        bytes.shrink_to_fit();
        return true;
    }
};
