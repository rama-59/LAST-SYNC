#pragma once

#include <string>
#include "ClientSettings.h"

/**
 * @brief ClientSettingsのファイル入出力を提供します。
 */
namespace ClientSettingsSerializer
{
    inline constexpr char CONNECTION_CHOICE_PATH[] = "Data/Settings/ClientConnection.hkconnection";

    /** @brief 接続先一覧を読み込み、旧番号を画面の3種類へ対応させます。元ファイルは変更しません。 */
    bool LoadProfiles(const std::string& _filePath, ClientConnectionProfiles& _profiles);
    /** @brief 前回選んだ接続方法だけを個人設定から読み込みます。 */
    bool LoadConnectionChoice(ClientConnectionProfileId& _profileId);
    /** @brief 選択だけを個人設定へ原子的に保存します。アドレス一覧には書き込みません。 */
    bool SaveConnectionChoice(ClientConnectionProfileId _profileId);

    /**
     * @brief クライアント接続設定をファイルから読み込みます。
     * @details 旧版の単一設定・4番号と、新版の3種類のprofileブロックを版に応じて読み込みます。
     * @param[in] _filePath 読み込む設定ファイルのパスです。
     * @param[out] _settings 読み込んだ設定の出力先です。
     * @return 読み込みと設定値の検証に成功した場合はtrueを返します。
     */
    bool Load(const std::string& _filePath, ClientSettings& _settings);

    /**
     * @brief クライアント接続設定をファイルへ保存します。
     * @details 単一の接続先を旧形式で保存します。プロファイル一覧やコメントは保持しません。
     * @param[in] _filePath 保存先の設定ファイルのパスです。
     * @param[in] _settings 保存する設定です。
     * @return 保存と設定値の検証に成功した場合はtrueを返します。
     */
    bool Save(const std::string& _filePath, const ClientSettings& _settings);
}


