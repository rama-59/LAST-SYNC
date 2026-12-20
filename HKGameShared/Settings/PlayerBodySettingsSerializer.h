#pragma once

#include <string>

struct PlayerBodyDimensions;

/**
 * @brief プレイヤーCapsule寸法のファイル入出力を提供します。
 * @note サーバーとクライアントが同じファイルを読み込むことで、
 *       当たり判定の大きさを一致させます。
 */
namespace PlayerBodySettingsSerializer
{
    //! 既定の設定ファイルパスです。
    inline constexpr char DEFAULT_FILE_PATH[] = "Data/Settings/PlayerBody.hksettings";

    /**
     * @brief 設定ファイルを読み込みます。
     * @param[in] _filePath 読み込む設定ファイルのパスです。
     * @param[out] _dimensions 読み込んだ寸法の出力先です。
     * @return 読み込みと検証に成功した場合はtrueを返します。
     */
    bool Load(const std::string& _filePath, PlayerBodyDimensions& _dimensions);

    /**
     * @brief 寸法をファイルへ保存します。
     * @param[in] _filePath 保存先の設定ファイルパスです。
     * @param[in] _dimensions 保存する寸法です。
     * @return 保存に成功した場合はtrueを返します。
     */
    bool Save(const std::string& _filePath, const PlayerBodyDimensions& _dimensions);

    /**
     * @brief 既定パスから読み込み、PlayerBodyへ適用します。
     * @return 適用できた場合はtrueを返します。失敗時は既定値のままです。
     */
    bool LoadAndApply();

    /**
     * @brief 指定パスから読み込み、未作成の場合だけ既定値を作成して適用します。
     * @param[in] _filePath 読み込む設定ファイルのパスです。
     * @return 読み込みと適用に成功した場合はtrueです。既定値作成時と既存ファイル拒否時はfalseです。
     */
    bool LoadAndApply(const std::string& _filePath);
}
