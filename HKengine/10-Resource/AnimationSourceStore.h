#pragma once

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

/** @brief クリップ名に対応する外部アニメーションファイルの設定です。 */
struct AnimationSourceSetting
{
    std::string m_clipName; //!< ゲーム内で使うクリップ名です。
    std::string m_sourcePath; //!< クリップを読み込む外部ファイルのパスです。
};

/** @brief モデルとクリップごとのアニメーションファイル指定を永続化します。 */
class AnimationSourceStore
{
public:
    /** @brief 対象モデルの全指定をキー昇順で取得します。 @param[in] _modelPath 本体モデルのパスです。 @return 設定のコピー一覧です。 */
    std::vector<AnimationSourceSetting> CollectByModel(const std::string& _modelPath) const;
    /** @brief アニメーションソース設定を読み込みます。 @param[in] _filePath 設定ファイルのパスです。 */
    explicit AnimationSourceStore(
        std::filesystem::path _filePath = "Data/Models/AnimationClipSource.json");

    /** @brief モデルとクリップに対応する設定を検索します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _clipName クリップ名です。 @return 登録済み設定、未登録時はnullptrです。 */
    const AnimationSourceSetting* Find(
        const std::string& _modelPath,
        const std::string& _clipName) const;

    /** @brief モデルとクリップの設定を登録または更新します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _setting 登録する設定です。 */
    void Upsert(
        const std::string& _modelPath,
        const AnimationSourceSetting& _setting);

    /** @brief モデルとクリップの設定を削除します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _clipName クリップ名です。 @return 削除できた場合はtrueです。 */
    bool Remove(
        const std::string& _modelPath,
        const std::string& _clipName);

    /** @brief 設定をJSONファイルへ保存します。 @return 保存に成功した場合はtrueです。 */
    bool Save() const;

private:
    /** @brief JSONファイルから設定を読み込みます。 */
    void Load();

    /** @brief 保存用の正規化済みキーを作成します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _clipName クリップ名です。 @return 保存用キーです。 */
    static std::string MakeKey(
        const std::string& _modelPath,
        const std::string& _clipName);

    std::filesystem::path m_filePath; //!< 保存対象の設定ファイルです。
    std::unordered_map<std::string, AnimationSourceSetting> m_settings; //!< 正規化キーごとの設定です。
};
