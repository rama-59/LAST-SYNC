#include "PlayerBodySettingsSerializer.h"

#include "02-Debug/Logger.h"
#include "08-Platform/DataPathResolver.h"
#include "HKGameShared/Physics/PlayerBody.h"
#include "10-Resource/JsonStoreSupport.h"

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>

namespace
{
    constexpr char SETTINGS_SIGNATURE[] = "HKPLAYERBODY_SETTINGS"; //!< 設定ファイルの識別子です。
    constexpr std::uint32_t SETTINGS_VERSION = 1; //!< 設定ファイルの版番号です。
}

// プレイヤーCapsule寸法の設定ファイルを読み込む関数
bool PlayerBodySettingsSerializer::Load(
    const std::string& _filePath,
    PlayerBodyDimensions& _dimensions)
{
    std::ifstream input(DataPathResolver::Resolve(_filePath));
    if (!input)
    {
        return false;
    }

    std::string signature;
    std::uint32_t version = 0;
    input >> signature >> version;
    if (!input || signature != SETTINGS_SIGNATURE || version != SETTINGS_VERSION)
    {
        return false;
    }

    PlayerBodyDimensions loaded{};
    std::string key;
    while (input >> key)
    {
        if (key == "capsule_radius")
        {
            input >> loaded.m_radius;
        }
        else if (key == "capsule_half_height")
        {
            input >> loaded.m_halfHeight;
        }
        else
        {
            // 未知のキーは値ごと読み飛ばします。
            std::string ignored;
            input >> ignored;
        }

        if (!input)
        {
            return false;
        }
    }

    if (!PlayerBody::IsValid(loaded))
    {
        return false;
    }

    _dimensions = loaded;
    return true;
}

// プレイヤーCapsule寸法をファイルへ保存する関数
bool PlayerBodySettingsSerializer::Save(
    const std::string& _filePath,
    const PlayerBodyDimensions& _dimensions)
{
    if (!PlayerBody::IsValid(_dimensions))
    {
        return false;
    }

    std::ostringstream output;
    output << SETTINGS_SIGNATURE << ' ' << SETTINGS_VERSION << '\n'
        << std::setprecision(9)
        << "capsule_radius " << _dimensions.m_radius << '\n'
        << "capsule_half_height " << _dimensions.m_halfHeight << '\n';
    // 書式化が失敗した内容で既存の設定ファイルを置き換えないようにします。
    if (!output.good())
    {
        return false;
    }
    return JsonStoreSupport::WriteAtomically(
        DataPathResolver::Resolve(_filePath), output.str());
}

// 既定パスから読み込み、PlayerBodyへ適用する関数
bool PlayerBodySettingsSerializer::LoadAndApply()
{
    return LoadAndApply(DEFAULT_FILE_PATH);
}

// 指定パスから読み込み、未作成なら既定値を保存して適用する関数
bool PlayerBodySettingsSerializer::LoadAndApply(const std::string& _filePath)
{
    PlayerBodyDimensions dimensions{};
    if (!Load(_filePath, dimensions))
    {
        PlayerBody::Reset();
        const std::filesystem::path resolvedPath = DataPathResolver::Resolve(_filePath);
        std::error_code errorCode;
        const bool exists = std::filesystem::exists(resolvedPath, errorCode);
        bool isDefaultSaved = false;
        if (!errorCode && !exists)
        {
            isDefaultSaved = Save(_filePath, PlayerBody::Get());
        }
        if (isDefaultSaved)
        {
            Logger::Info(
                "[PlayerBody] Default capsule settings created. Path = "
                + _filePath);
        }
        else
        {
            Logger::Warning(
                "[PlayerBody] Capsule settings were rejected and preserved. Defaults are used. Path = "
                + _filePath);
        }
        return false;
    }

    if (!PlayerBody::Set(dimensions))
    {
        PlayerBody::Reset();
        return false;
    }

    Logger::Info(
        "[PlayerBody] Capsule loaded. Radius = " + std::to_string(dimensions.m_radius)
        + ", Height = " + std::to_string(dimensions.m_halfHeight * 2.0f));
    return true;
}
