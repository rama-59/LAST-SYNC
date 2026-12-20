#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include "AttachmentOffsetStore.h"

/** @brief クリップ1つに対する付属モデルの表示設定です。 */
struct ClipAttachmentSetting
{
    std::string m_clipName; //!< 表示用のクリップ名です（原文の大文字小文字を保持します）。
    bool m_isVisible = false; //!< そのクリップで付属モデルを描画する場合はtrueです。
    std::string m_attachmentModelPath; //!< 表示する付属モデルのパスです。空なら既定モデルを使います。
    bool m_hasPoseOverride = false; //!< 専用姿勢を使用する場合はtrueです。
    AttachmentOffset m_pose; //!< クリップ全体に適用する姿勢です。
    std::optional<Vector3> m_leftPalmContact; //!< 左手で支える付属モデル上の接点です。
};

/** @brief 本体モデル・アタッチメント識別名・クリップ名ごとの表示設定を永続化します。 */
class ClipAttachmentStore
{
public:
    /** @brief クリップ別表示設定ストアを読み込みます。 @param[in] _filePath ストアファイルのパスです。 */
    explicit ClipAttachmentStore(
        std::filesystem::path _filePath = "Data/Models/ClipAttachment.json");

    /** @brief モデル・識別名・クリップ名に対応する設定を検索します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _attachmentKey アタッチメント識別名です。 @param[in] _clipName クリップ名です。 @return 登録済みの設定、未登録時はnullptrです。 */
    const ClipAttachmentSetting* Find(
        const std::string& _modelPath,
        const std::string& _attachmentKey,
        const std::string& _clipName) const;

    /** @brief 設定を登録または更新します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _attachmentKey アタッチメント識別名です。 @param[in] _setting 登録する設定です。clipNameを識別に使います。 */
    void Upsert(
        const std::string& _modelPath,
        const std::string& _attachmentKey,
        const ClipAttachmentSetting& _setting);

    /** @brief 設定を削除します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _attachmentKey アタッチメント識別名です。 @param[in] _clipName クリップ名です。 @return 削除できた場合はtrueです。 */
    bool Remove(
        const std::string& _modelPath,
        const std::string& _attachmentKey,
        const std::string& _clipName);

    /** @brief 設定をJSONファイルへ保存します。 @return 保存に成功した場合はtrueです。 */
    bool Save() const;

private:
    /** @brief JSONファイルから設定を読み込みます。 */
    void Load();

    /** @brief 保存用の正規化済みキーを作成します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _attachmentKey アタッチメント識別名です。 @param[in] _clipName クリップ名です。 @return 保存用キーです。 */
    static std::string MakeKey(
        const std::string& _modelPath,
        const std::string& _attachmentKey,
        const std::string& _clipName);

    std::filesystem::path m_filePath; //!< 保存対象のストアファイルです。
    std::unordered_map<std::string, ClipAttachmentSetting> m_settings; //!< 正規化キーごとの設定です。
};

/** @brief クリップ切り替え時に適用する付属モデルの状態を解決します。 */
namespace ClipAttachmentResolver
{
    /** @brief クリップ切り替え時に適用する付属モデルの状態です。 */
    struct ClipAttachmentDecision
    {
        bool m_isVisible = false; //!< 描画する場合はtrueです。
        std::string m_modelPath; //!< 適用するモデルパスです。空なら差し替えません。
        AttachmentOffset m_pose; //!< 上書きと既定値を解決した姿勢です。
    };

    /**
     * @brief 保存設定と既定値からクリップ再生時の付属モデル状態を決めます。
     * @param[in] _stored 保存済みの設定です。未登録の場合はnullptrを渡します。
     * @param[in] _fallbackVisible 未登録時に使う表示可否です。
     * @param[in] _defaultModelPath 設定にモデル指定が無い場合に使う既定モデルパスです。
     * @return 適用する表示可否とモデルパスです。
     */
    ClipAttachmentDecision Resolve(
        const ClipAttachmentSetting* _stored,
        bool _fallbackVisible,
        const std::string& _defaultModelPath,
        const AttachmentOffset& _defaultPose = {});
}
