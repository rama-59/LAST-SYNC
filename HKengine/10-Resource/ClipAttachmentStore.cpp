#include "ClipAttachmentStore.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <utility>
#include <vector>

#include "08-Platform/DataPathResolver.h"
#include "10-Resource/ResourcePaths.h"
#include "10-Resource/JsonStoreSupport.h"

namespace
{

    // 文字列を大文字小文字を区別しない保存形式へ変換する関数
    std::string NormalizeCase(const std::string& _value)
    {
        std::string normalized = _value;
        std::transform(normalized.begin(), normalized.end(), normalized.begin(),
            [](unsigned char _character)
            {
                return static_cast<char>(std::tolower(_character));
            });
        return normalized;
    }

    // クリップ名をキーから分離する関数
    bool SplitKey(
        const std::string& _rawKey,
        std::string& _modelPath,
        std::string& _attachmentKey,
        std::string& _clipName)
    {
        const std::size_t clipSeparator = _rawKey.find_last_of('|');
        if (clipSeparator == std::string::npos || clipSeparator == 0
            || clipSeparator + 1 >= _rawKey.size())
        {
            return false;
        }

        const std::size_t attachmentSeparator = _rawKey.find_last_of('|', clipSeparator - 1);
        if (attachmentSeparator == std::string::npos || attachmentSeparator == 0
            || attachmentSeparator + 1 >= clipSeparator)
        {
            return false;
        }

        _modelPath = _rawKey.substr(0, attachmentSeparator);
        _attachmentKey = _rawKey.substr(
            attachmentSeparator + 1,
            clipSeparator - attachmentSeparator - 1);
        _clipName = _rawKey.substr(clipSeparator + 1);
        return !_modelPath.empty() && !_attachmentKey.empty() && !_clipName.empty();
    }
}

// クリップ別表示設定ストアを読み込む関数
ClipAttachmentStore::ClipAttachmentStore(std::filesystem::path _filePath)
    : m_filePath(DataPathResolver::Resolve(std::move(_filePath)))
{
    Load();
}

// モデル・識別名・クリップ名から正規化済みキーを作成する関数
std::string ClipAttachmentStore::MakeKey(
    const std::string& _modelPath,
    const std::string& _attachmentKey,
    const std::string& _clipName)
{
    return ResourcePaths::NormalizeKey(_modelPath) + '|'
        + NormalizeCase(_attachmentKey) + '|'
        + NormalizeCase(_clipName);
}

// モデル・識別名・クリップ名に対応する設定を検索する関数
const ClipAttachmentSetting* ClipAttachmentStore::Find(
    const std::string& _modelPath,
    const std::string& _attachmentKey,
    const std::string& _clipName) const
{
    if (_modelPath.empty() || _attachmentKey.empty() || _clipName.empty()
        || _clipName.find('|') != std::string::npos)
    {
        return nullptr;
    }

    const auto found = m_settings.find(MakeKey(_modelPath, _attachmentKey, _clipName));
    if (found == m_settings.end())
    {
        return nullptr;
    }
    return &found->second;
}

// クリップ別表示設定を登録または更新する関数
void ClipAttachmentStore::Upsert(
    const std::string& _modelPath,
    const std::string& _attachmentKey,
    const ClipAttachmentSetting& _setting)
{
    if (_modelPath.empty() || _attachmentKey.empty() || _setting.m_clipName.empty()
        || _setting.m_clipName.find('|') != std::string::npos
        || (_setting.m_hasPoseOverride && !AttachmentOffsetStore::IsValidPose(_setting.m_pose)))
    {
        return;
    }

    m_settings[MakeKey(_modelPath, _attachmentKey, _setting.m_clipName)] = _setting;
}

// クリップ別表示設定を削除する関数
bool ClipAttachmentStore::Remove(
    const std::string& _modelPath,
    const std::string& _attachmentKey,
    const std::string& _clipName)
{
    if (_modelPath.empty() || _attachmentKey.empty() || _clipName.empty()
        || _clipName.find('|') != std::string::npos)
    {
        return false;
    }
    return m_settings.erase(MakeKey(_modelPath, _attachmentKey, _clipName)) != 0;
}

// クリップ別表示設定をJSONファイルへ保存する関数
bool ClipAttachmentStore::Save() const
{
    std::vector<std::string> keys;
    keys.reserve(m_settings.size());
    for (const auto& [key, setting] : m_settings)
    {
        (void)setting;
        keys.push_back(key);
    }
    std::sort(keys.begin(), keys.end());

    std::ostringstream output;

    output << "{\n" << std::setprecision(9);
    for (std::size_t index = 0; index < keys.size(); ++index)
    {
        const ClipAttachmentSetting& setting = m_settings.at(keys[index]);
        output << "  \"" << JsonStoreSupport::Escape(keys[index]) << "\": {\n"
            << "    \"clipName\": \"" << JsonStoreSupport::Escape(setting.m_clipName) << "\",\n"
            << "    \"isVisible\": ";
        if (setting.m_isVisible)
        {
            output << "true";
        }
        else
        {
            output << "false";
        }
        output << ",\n    \"attachmentModelPath\": \""
            << JsonStoreSupport::Escape(setting.m_attachmentModelPath) << "\"";
        if (setting.m_leftPalmContact)
        {
            const auto& point = *setting.m_leftPalmContact;
            output << ",\n    \"leftPalmContact\": [" << point.x << ", " << point.y << ", " << point.z << "]";
        }
        if (setting.m_hasPoseOverride)
        {
            const auto& pose = setting.m_pose;
            output << ",\n    \"hasPoseOverride\": true,\n"
                << "    \"socketBoneName\": \"" << JsonStoreSupport::Escape(pose.m_socketBoneName) << "\",\n"
                << "    \"positionOffset\": [" << pose.m_positionOffset.x << ", " << pose.m_positionOffset.y << ", " << pose.m_positionOffset.z << "],\n"
                << "    \"rotationEulerDegrees\": [" << pose.m_rotationEulerDegrees.x << ", " << pose.m_rotationEulerDegrees.y << ", " << pose.m_rotationEulerDegrees.z << "],\n"
                << "    \"uniformScale\": " << pose.m_uniformScale << ",\n"
                << "    \"inheritBodyScale\": ";
            if (pose.m_isInheritingBodyScale)
            {
                output << "true";
            }
            else
            {
                output << "false";
            }
        }
        output << "\n  }";
        if (index + 1 == keys.size())
        {
            output << "\n";
        }
        else
        {
            output << ",\n";
        }
    }
    output << "}\n";
    // バッファの書き込み失敗も保存結果へ反映します。
    if (!output.good())
    {
        return false;
    }
    return JsonStoreSupport::WriteAtomically(m_filePath, output.str());
}

// JSONファイルからクリップ別表示設定を読み込む関数
void ClipAttachmentStore::Load()
{
    m_settings.clear();

    std::ifstream input(m_filePath);
    if (!input)
    {
        return;
    }

    const std::string json{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    JsonStoreSupport::Value root;
    if (!JsonStoreSupport::Parse(json, root))
    {
        return;
    }
    if (root.m_type != JsonStoreSupport::Value::TYPE::OBJECT)
    {
        return;
    }
    for (const auto& [rawKey, entry] : root.m_object)
    {
        std::string modelPath;
        std::string attachmentKey;
        std::string ignoredClipName;
        const std::string* clipName = nullptr;
        const bool* isVisible = nullptr;
        if (entry.m_type == JsonStoreSupport::Value::TYPE::OBJECT)
        {
            clipName = JsonStoreSupport::String(entry, "clipName");
            isVisible = JsonStoreSupport::Bool(entry, "isVisible");
        }
        const bool isKeySplit = SplitKey(rawKey, modelPath, attachmentKey, ignoredClipName);
        if (!isKeySplit || clipName == nullptr || isVisible == nullptr)
        {
            continue;
        }
        ClipAttachmentSetting setting;
        setting.m_clipName = *clipName;
        setting.m_isVisible = *isVisible;
        const std::string* model = JsonStoreSupport::String(entry, "attachmentModelPath");
        if (model != nullptr)
        {
            setting.m_attachmentModelPath = *model;
        }
        setting.m_pose.m_attachmentModelPath = setting.m_attachmentModelPath;
        Vector3 point{};
        if (JsonStoreSupport::Vector3(entry, "leftPalmContact", point.x, point.y, point.z)
            && std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z))
        {
            setting.m_leftPalmContact = point;
        }
        if (const bool* hasPose = JsonStoreSupport::Bool(entry, "hasPoseOverride"); hasPose != nullptr && *hasPose)
        {
            const std::string* socket = JsonStoreSupport::String(entry, "socketBoneName");
            const bool* inherit = JsonStoreSupport::Bool(entry, "inheritBodyScale");
            if (socket == nullptr || inherit == nullptr)
            {
                continue;
            }
            if (!JsonStoreSupport::Vector3(entry, "positionOffset", setting.m_pose.m_positionOffset.x, setting.m_pose.m_positionOffset.y, setting.m_pose.m_positionOffset.z))
            {
                continue;
            }
            if (!JsonStoreSupport::Vector3(entry, "rotationEulerDegrees", setting.m_pose.m_rotationEulerDegrees.x, setting.m_pose.m_rotationEulerDegrees.y, setting.m_pose.m_rotationEulerDegrees.z))
            {
                continue;
            }
            if (!JsonStoreSupport::Number(entry, "uniformScale", setting.m_pose.m_uniformScale))
            {
                // 上書き指定がある場合は、姿勢の全項目が揃っている必要があります。
                continue;
            }
            setting.m_hasPoseOverride = true;
            setting.m_pose.m_socketBoneName = *socket;
            setting.m_pose.m_isInheritingBodyScale = *inherit;
        }
        Upsert(modelPath, attachmentKey, setting);
    }
}

// 保存設定と既定値から付属モデルの表示状態を解決する関数
ClipAttachmentResolver::ClipAttachmentDecision ClipAttachmentResolver::Resolve(
    const ClipAttachmentSetting* _stored,
    bool _fallbackVisible,
    const std::string& _defaultModelPath,
    const AttachmentOffset& _defaultPose)
{
    if (_stored == nullptr)
    {
        return { _fallbackVisible, _defaultModelPath, _defaultPose };
    }
    ClipAttachmentDecision decision;
    decision.m_isVisible = _stored->m_isVisible;
    if (_stored->m_attachmentModelPath.empty())
    {
        decision.m_modelPath = _defaultModelPath;
    }
    else
    {
        decision.m_modelPath = _stored->m_attachmentModelPath;
    }
    // クリップ固有の姿勢があるときだけ、共通の姿勢を置き換えます。
    if (_stored->m_hasPoseOverride)
    {
        decision.m_pose = _stored->m_pose;
    }
    else
    {
        decision.m_pose = _defaultPose;
    }
    return decision;
}
