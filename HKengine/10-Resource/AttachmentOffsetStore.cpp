#include "AttachmentOffsetStore.h"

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

    // アタッチメント補正値が有限で利用可能か確認する関数
    bool IsFiniteAttachmentOffset(const AttachmentOffset& _offset)
    {
        return AttachmentOffsetStore::IsValidPose(_offset);
    }

    // 識別名を大文字小文字を区別しない保存形式へ変換する関数
    std::string NormalizeAttachmentName(const std::string& _key)
    {
        std::string normalized = _key;
        std::transform(normalized.begin(), normalized.end(), normalized.begin(),
            [](unsigned char _character)
            {
                return static_cast<char>(std::tolower(_character));
            });
        return normalized;
    }
}

// アタッチメント補正ストアを読み込む関数
AttachmentOffsetStore::AttachmentOffsetStore(std::filesystem::path _filePath)
    : m_filePath(DataPathResolver::Resolve(std::move(_filePath)))
{
    Load();
}

// モデルパスと識別名から正規化済みキーを作成する関数
std::string AttachmentOffsetStore::MakeKey(
    const std::string& _modelPath,
    const std::string& _key)
{
    return ResourcePaths::NormalizeKey(_modelPath) + '|' + NormalizeAttachmentName(_key);
}

// モデルと識別名に対応する補正値を検索する関数
const AttachmentOffset* AttachmentOffsetStore::Find(
    const std::string& _modelPath,
    const std::string& _key) const
{
    const auto found = m_offsets.find(MakeKey(_modelPath, _key));
    if (found == m_offsets.end())
    {
        return nullptr;
    }
    return &found->second;
}

// モデルと識別名へ補正値を登録または更新する関数
void AttachmentOffsetStore::Upsert(
    const std::string& _modelPath,
    const std::string& _key,
    const AttachmentOffset& _offset)
{
    if (_modelPath.empty() || _key.empty() || !IsFiniteAttachmentOffset(_offset))
    {
        return;
    }
    m_offsets[MakeKey(_modelPath, _key)] = _offset;
}

// 補正値をJSONファイルへ保存する関数
bool AttachmentOffsetStore::Save() const
{
    std::vector<std::string> keys;
    keys.reserve(m_offsets.size());
    for (const auto& [key, offset] : m_offsets)
    {
        (void)offset;
        keys.push_back(key);
    }
    std::sort(keys.begin(), keys.end());

    std::ostringstream output;

    output << "{\n" << std::setprecision(9);
    for (std::size_t index = 0; index < keys.size(); ++index)
    {
        const AttachmentOffset& offset = m_offsets.at(keys[index]);
        output << "  \"" << JsonStoreSupport::Escape(keys[index]) << "\": {\n"
            << "    \"socketBoneName\": \"" << JsonStoreSupport::Escape(offset.m_socketBoneName) << "\",\n"
            << "    \"positionOffset\": ["
            << offset.m_positionOffset.x << ", "
            << offset.m_positionOffset.y << ", "
            << offset.m_positionOffset.z << "],\n"
            << "    \"rotationEulerDegrees\": ["
            << offset.m_rotationEulerDegrees.x << ", "
            << offset.m_rotationEulerDegrees.y << ", "
            << offset.m_rotationEulerDegrees.z << "],\n"
            << "    \"uniformScale\": " << offset.m_uniformScale << ",\n"
            << "    \"attachmentModelPath\": \""
            << JsonStoreSupport::Escape(offset.m_attachmentModelPath) << "\",\n"
            << "    \"inheritBodyScale\": ";
        if (offset.m_isInheritingBodyScale)
        {
            output << "true";
        }
        else
        {
            output << "false";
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

// JSONファイルから補正値を読み込む関数
void AttachmentOffsetStore::Load()
{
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
        const std::size_t separator = rawKey.find_last_of('|');
        if (separator == std::string::npos || entry.m_type != JsonStoreSupport::Value::TYPE::OBJECT)
        {
            continue;
        }
        const std::string* socket = JsonStoreSupport::String(entry, "socketBoneName");
        AttachmentOffset offset;
        const std::string* modelPath = JsonStoreSupport::String(entry, "attachmentModelPath");
        const bool* inherit = JsonStoreSupport::Bool(entry, "inheritBodyScale");
        if (socket == nullptr)
        {
            continue;
        }
        if (!JsonStoreSupport::Vector3(entry, "positionOffset", offset.m_positionOffset.x, offset.m_positionOffset.y, offset.m_positionOffset.z))
        {
            continue;
        }
        if (!JsonStoreSupport::Vector3(entry, "rotationEulerDegrees", offset.m_rotationEulerDegrees.x, offset.m_rotationEulerDegrees.y, offset.m_rotationEulerDegrees.z))
        {
            continue;
        }
        if (!JsonStoreSupport::Number(entry, "uniformScale", offset.m_uniformScale))
        {
            // 必須の姿勢を復元できなければ、不完全な設定を登録しません。
            continue;
        }
        offset.m_socketBoneName = *socket;
        if (modelPath != nullptr)
        {
            offset.m_attachmentModelPath = *modelPath;
        }
        offset.m_isInheritingBodyScale = inherit == nullptr || *inherit;
        Upsert(rawKey.substr(0, separator), rawKey.substr(separator + 1), offset);
    }
}

