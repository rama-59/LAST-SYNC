#pragma once

#include <filesystem>
#include <string>
#include <unordered_map>

#include "03-Math/Vector.h"

/** @brief 1ボーンへ適用するローカル位置・回転補正値です。 */
struct BoneCorrection
{
    Vector3 m_positionOffset{}; //!< ボーンローカルの位置補正です。
    Vector3 m_rotationEulerDegrees{}; //!< ボーンローカルの回転補正です（XYZ順）。
};

/** @brief モデルパスとボーン名ごとの補正値を永続化します。 */
class BoneCorrectionStore
{
public:
    /** @brief ボーン補正ストアを読み込みます。 @param[in] _filePath ストアファイルのパスです。 */
    explicit BoneCorrectionStore(
        std::filesystem::path _filePath = "Data/Models/BoneCorrection.json");

    /** @brief モデルパスとボーン名に対応する補正を検索します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _boneName ボーン名です。 @return 登録済みの値、未登録時はnullptrです。 */
    const BoneCorrection* Find(
        const std::string& _modelPath,
        const std::string& _boneName) const;

    /** @brief モデルパスとボーン名へ補正を登録または更新します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _boneName ボーン名です。 @param[in] _correction 登録する補正です。 */
    void Upsert(
        const std::string& _modelPath,
        const std::string& _boneName,
        const BoneCorrection& _correction);

    /** @brief モデルパスとボーン名の補正を削除します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _boneName ボーン名です。 @return 登録値を削除できた場合はtrueです。 */
    bool Remove(
        const std::string& _modelPath,
        const std::string& _boneName);

    /** @brief 補正値をJSONファイルへ保存します。 @return 保存に成功した場合はtrueです。 */
    bool Save() const;

private:
    /** @brief JSONファイルから補正値を読み込みます。 */
    void Load();
    /** @brief モデルパスとボーン名から正規化済みキーを作成します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _boneName ボーン名です。 @return 保存用キーです。 */
    static std::string MakeKey(
        const std::string& _modelPath,
        const std::string& _boneName);

    std::filesystem::path m_filePath; //!< 保存対象のストアファイルです。
    std::unordered_map<std::string, BoneCorrection> m_corrections; //!< 正規化キーごとの補正値です。
};

