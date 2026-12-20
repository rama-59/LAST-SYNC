#pragma once

#include <filesystem>
#include <string>
#include <unordered_map>

#include "13-Render/Core/ModelPresentation.h"

/**
 * @brief モデルパスごとの表示補正値を永続化します。
 */
class ModelPresentationStore
{
public:
    /**
     * @brief 表示補正ストアを読み込みます。
     * @param[in] _filePath ストアファイルのパスです。
     */
    explicit ModelPresentationStore(
        std::filesystem::path _filePath = "Data/Models/ModelPresentation.json");

    /**
     * @brief モデルパスに対応する表示補正値を検索します。
     * @param[in] _modelPath 検索するモデルパスです。
     * @return 登録済みの値、未登録または不正時はnullptrです。
     */
    const ModelPresentation* Find(const std::string& _modelPath) const;

    /**
     * @brief モデルパスに表示補正値を登録または更新します。
     * @param[in] _modelPath 登録するモデルパスです。
     * @param[in] _presentation 登録する表示補正値です。
     */
    void Upsert(const std::string& _modelPath, const ModelPresentation& _presentation);

    /**
     * @brief 表示補正値をJSONファイルへ保存します。
     * @return 保存に成功した場合はtrueです。
     */
    bool Save() const;

private:
    /**
     * @brief JSONファイルから表示補正値を読み込みます。
     */
    void Load();

    std::filesystem::path m_filePath; //!< 保存対象のストアファイルです。
    std::unordered_map<std::string, ModelPresentation> m_presentations; //!< 正規化パスごとの補正値です。
};
