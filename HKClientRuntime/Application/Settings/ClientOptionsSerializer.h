#pragma once

#include <string>
#include <string_view>

#include "HKClientRuntime/Application/Settings/ClientOptions.h"

/**
 * @brief クライアント個人設定のファイル入出力を行う名前空間です。
 */
namespace ClientOptionsSerializer
{
    /** @brief 既定の保存先です。 */
    inline constexpr std::string_view DEFAULT_PATH = "Data/Settings/ClientOptions.hkoptions";

    /**
     * @brief 個人設定を読み込みます。
     * @param[in] _filePath 読み込むファイルです。
     * @param[out] _options 読み込んだ設定です。失敗時は変更しません。
     * @return 読み込めた場合はtrueです。ファイルが無い場合はfalseを返し、呼び出し側は既定値を使います。
     * @note 範囲外の値は丸め、未知のキーは無視します。
     */
    bool Load(const std::string& _filePath, ClientOptions& _options);

    /**
     * @brief 個人設定を保存します。
     * @param[in] _filePath 保存先のファイルです。
     * @param[in] _options 保存する設定です。範囲外の値は丸めて保存します。
     * @return 保存できた場合はtrueです。
     */
    bool Save(const std::string& _filePath, const ClientOptions& _options);
}
