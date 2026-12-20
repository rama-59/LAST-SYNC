#pragma once

#include <filesystem>
#include <cmath>
#include <string>
#include <unordered_map>

#include "03-Math/Vector.h"

/** @brief アタッチメントのボーン接続とローカル補正値です。 */
struct AttachmentOffset
{
    std::string m_socketBoneName; //!< 追従先ボーン名です。
    Vector3 m_positionOffset{}; //!< ボーンローカルの位置補正です。
    Vector3 m_rotationEulerDegrees{}; //!< ボーンローカルの回転補正です（XYZ順）。
    float m_uniformScale = 1.0f; //!< 付属モデルの一様倍率です。
    std::string m_attachmentModelPath; //!< 付属モデルのパスです。空なら呼び出し側の既定値を使います。
    bool m_isInheritingBodyScale = true; //!< 本体の表示スケールを継承する場合はtrueです。
};

/** @brief モデルとアタッチメント識別名ごとの補正値を永続化します。 */
class AttachmentOffsetStore
{
public:
    /** @brief 保存可能な有限の姿勢か検証します。 @param[in] _pose 検証対象です。 @return ソケット名と位置・回転・正の倍率が有効ならtrueです。 */
    static bool IsValidPose(const AttachmentOffset& _pose)
    {
        return !_pose.m_socketBoneName.empty()
            && std::isfinite(_pose.m_positionOffset.x) && std::isfinite(_pose.m_positionOffset.y)
            && std::isfinite(_pose.m_positionOffset.z) && std::isfinite(_pose.m_rotationEulerDegrees.x)
            && std::isfinite(_pose.m_rotationEulerDegrees.y) && std::isfinite(_pose.m_rotationEulerDegrees.z)
            && std::isfinite(_pose.m_uniformScale) && _pose.m_uniformScale > 0.0f;
    }
    /** @brief アタッチメント補正ストアを読み込みます。 @param[in] _filePath ストアファイルのパスです。 */
    explicit AttachmentOffsetStore(
        std::filesystem::path _filePath = "Data/Models/AttachmentOffset.json");

    /** @brief モデルと識別名に対応する補正値を検索します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _key 識別名です。 @return 登録済みの値、未登録時はnullptrです。 */
    const AttachmentOffset* Find(
        const std::string& _modelPath,
        const std::string& _key) const;

    /** @brief モデルと識別名へ補正値を登録または更新します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _key 識別名です。 @param[in] _offset 登録する補正値です。 */
    void Upsert(
        const std::string& _modelPath,
        const std::string& _key,
        const AttachmentOffset& _offset);

    /** @brief 補正値をJSONファイルへ保存します。 @return 保存に成功した場合はtrueです。 */
    bool Save() const;

private:
    /** @brief JSONファイルから補正値を読み込みます。 */
    void Load();
    /** @brief モデルパスと識別名から正規化済みキーを作成します。 @param[in] _modelPath 本体モデルのパスです。 @param[in] _key 識別名です。 @return 保存用キーです。 */
    static std::string MakeKey(const std::string& _modelPath, const std::string& _key);

    std::filesystem::path m_filePath; //!< 保存対象のストアファイルです。
    std::unordered_map<std::string, AttachmentOffset> m_offsets; //!< 正規化キーごとの補正値です。
};

