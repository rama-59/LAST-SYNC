#pragma once

#include <filesystem>
#include <string>
#include <vector>

/** @brief アニメーションエディタへ登録したモデルの情報です。 */
struct EditorModelEntry
{
    std::string m_modelPath; //!< 最初に登録された元表記のモデルパスです。
};

/** @brief アニメーションエディタ用のモデル履歴を永続化します。 */
class EditorModelHistoryStore
{
public:
    /** @brief モデル履歴を読み込みます。 @param[in] _filePath 履歴JSONのパスです。 */
    explicit EditorModelHistoryStore(
        std::filesystem::path _filePath = "Data/Models/AnimationEditorModels.json");

    /** @brief 登録済みモデルを追加順で取得します。 @return モデル履歴です。 */
    const std::vector<EditorModelEntry>& GetEntries() const;

    /** @brief モデルを履歴へ追加します。 @param[in] _modelPath 追加するモデルパスです。 @return 追加した場合はtrueです。 */
    bool Add(const std::string& _modelPath);

    /** @brief モデルを履歴から削除します。 @param[in] _modelPath 削除するモデルパスです。 @return 削除した場合はtrueです。 */
    bool Remove(const std::string& _modelPath);

    /** @brief モデルが履歴にあるか確認します。 @param[in] _modelPath 検索するモデルパスです。 @return 登録済みの場合はtrueです。 */
    bool Contains(const std::string& _modelPath) const;

    /** @brief ゲーム側で選択したモデルパスを設定します。 @param[in] _modelPath 設定するモデルパスです。 */
    void SetGameModelPath(const std::string& _modelPath);

    /** @brief ゲーム側で選択したモデルパスを取得します。 @return 選択済みモデルパスです。 */
    const std::string& GetGameModelPath() const;

    /** @brief 履歴をJSONファイルへ保存します。 @return 保存に成功した場合はtrueです。 */
    bool Save() const;

private:
    /** @brief JSONファイルから履歴を読み込みます。 */
    void Load();

    std::filesystem::path m_filePath; //!< 保存先のJSONファイルです。
    std::vector<EditorModelEntry> m_entries; //!< 追加順のモデル履歴です。
    std::string m_gameModelPath; //!< ゲーム側で選択したモデルパスです。
};

/** @brief モデル履歴をコンボ表示用の名前へ変換します。 @param[in] _entries 変換するモデル履歴です。 @return 同名を識別できる表示名です。 */
std::vector<std::string> BuildModelDisplayNames(const std::vector<EditorModelEntry>& _entries);
