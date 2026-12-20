#include "MapDataSerializer.h"

#include "MapData.h"
#include "08-Platform/DataPathResolver.h"

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <limits>

namespace
{
    constexpr std::uint32_t LEGACY_MAP_VERSION = 1;
    constexpr std::uint32_t GROUND_MAP_VERSION = 2;
    constexpr std::uint32_t MODEL_MAP_VERSION = 3;
    constexpr std::uint32_t LIGHTING_MAP_VERSION = 4;
    constexpr std::uint32_t MAP_VERSION = 5;

    /**
     * @brief 文字列から浮動小数点値を読み込みます。
     * @param[in] _input 入力ストリームです。
     * @param[out] _value 読み込んだ値です。
     * @return 値を読み込めた場合はtrueを返します。
     */
    bool TryReadFloat(std::istream& _input, float& _value)
    {
        std::string text;
        _input >> text;
        if (!_input)
        {
            return false;
        }

        char* end = nullptr;
        const float parsedValue = std::strtof(text.c_str(), &end);
        if (end == text.c_str() || *end != '\0')
        {
            return false;
        }

        _value = parsedValue;
        return true;
    }

    /**
     * @brief マップ要素の値が利用可能か確認します。
     * @param[in] _objectData 検証する要素です。
     * @return 利用可能な場合はtrueを返します。
     */
    bool IsValidObject(const MapObjectData& _objectData)
    {
        const auto finite = [](const Vector3& _v) {
            return std::isfinite(_v.x) && std::isfinite(_v.y) && std::isfinite(_v.z);
        };
        if (!finite(_objectData.m_position) || !finite(_objectData.m_rotationDegrees)
            || !finite(_objectData.m_scale) || !finite(_objectData.m_color)
            || !finite(_objectData.m_collisionCenter) || !finite(_objectData.m_collisionHalfExtents)
            || _objectData.m_collisionHalfExtents.x <= 0 || _objectData.m_collisionHalfExtents.y <= 0
            || _objectData.m_collisionHalfExtents.z <= 0)
        {
            // 非有限の座標や大きさがない衝突形状は、移動・射線の判定に使えません。
            return false;
        }
        return !_objectData.m_name.empty()
            && _objectData.m_scale.x > 0.0f
            && _objectData.m_scale.y > 0.0f
            && _objectData.m_scale.z > 0.0f
            && (_objectData.m_type != MAP_OBJECT_TYPE::MODEL || !_objectData.m_modelPath.empty());
    }

    /**
     * @brief 読み込んだライティング値を既定値へ丸めます。
     * @param[in,out] _lighting 検証対象のライティングです。
     */
    void SanitizeLighting(SceneLighting& _lighting)
    {
        const SceneLighting defaults{};
        const float directionLengthSquared = _lighting.m_direction.x * _lighting.m_direction.x
            + _lighting.m_direction.y * _lighting.m_direction.y
            + _lighting.m_direction.z * _lighting.m_direction.z;
        if (!std::isfinite(directionLengthSquared) || directionLengthSquared <= 0.000001f)
        {
            _lighting.m_direction = defaults.m_direction;
        }
        if (!std::isfinite(_lighting.m_color.x)
            || !std::isfinite(_lighting.m_color.y)
            || !std::isfinite(_lighting.m_color.z))
        {
            _lighting.m_color = defaults.m_color;
        }
        if (!std::isfinite(_lighting.m_intensity) || _lighting.m_intensity < 0.0f)
        {
            _lighting.m_intensity = defaults.m_intensity;
        }
        if (!std::isfinite(_lighting.m_ambientColor.x)
            || !std::isfinite(_lighting.m_ambientColor.y)
            || !std::isfinite(_lighting.m_ambientColor.z))
        {
            _lighting.m_ambientColor = defaults.m_ambientColor;
        }
        if (!std::isfinite(_lighting.m_ambientIntensity) || _lighting.m_ambientIntensity < 0.0f)
        {
            _lighting.m_ambientIntensity = defaults.m_ambientIntensity;
        }
        if (!std::isfinite(_lighting.m_specularPower) || _lighting.m_specularPower <= 0.0f)
        {
            _lighting.m_specularPower = defaults.m_specularPower;
        }
        if (!std::isfinite(_lighting.m_specularIntensity) || _lighting.m_specularIntensity < 0.0f)
        {
            _lighting.m_specularIntensity = defaults.m_specularIntensity;
        }
    }
}

// 共通のHKMAPパーサーです。取得ファイルだけは配置要素の上限を指定します。
static bool ParseMapStream(std::istream& input, MapData& _mapData, std::size_t maximumObjects)
{
    if (!input)
    {
        return false;
    }

    std::string signature;
    std::uint32_t version = 0;
    input >> signature >> version;
    if (signature != "HKMAP"
        || (version != LEGACY_MAP_VERSION
            && version != GROUND_MAP_VERSION
            && version != MODEL_MAP_VERSION
            && version != LIGHTING_MAP_VERSION
            && version != MAP_VERSION))
    {
        return false;
    }

    MapData restoredMap;
    std::string token;
    input >> token >> std::quoted(restoredMap.m_name);
    if (!input || token != "map_name" || restoredMap.m_name.empty())
    {
        return false;
    }

    if (version >= LIGHTING_MAP_VERSION)
    {
        // 古い形式には照明項目がないため、対応する版だけ読み進めます。
        input >> token;
        // 途中で失敗したら後続の照明値は読みません。元の短絡評価と同じ読み取り位置を保ちます。
        bool hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_direction.x);
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_direction.y);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_direction.z);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_color.x);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_color.y);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_color.z);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_intensity);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_ambientColor.x);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_ambientColor.y);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_ambientColor.z);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_ambientIntensity);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_specularPower);
        }
        if (hasLightingValues)
        {
            hasLightingValues = TryReadFloat(input, restoredMap.m_lighting.m_specularIntensity);
        }
        // 影フラグの読み取りは従来どおり試み、その後で照明全体の成否を確認します。
        int isShadowEnabled = 1;
        input >> isShadowEnabled;
        if (!hasLightingValues || !input || token != "lighting")
        {
            return false;
        }
        restoredMap.m_lighting.m_isShadowEnabled = isShadowEnabled != 0;
        SanitizeLighting(restoredMap.m_lighting);
    }

    while (input >> token)
    {
        if (token != "object")
        {
            return false;
        }

        MapObjectData objectData;
        std::string typeName;
        input >> std::quoted(objectData.m_name) >> typeName
            >> objectData.m_position.x >> objectData.m_position.y >> objectData.m_position.z
            >> objectData.m_rotationDegrees.x >> objectData.m_rotationDegrees.y >> objectData.m_rotationDegrees.z
            >> objectData.m_scale.x >> objectData.m_scale.y >> objectData.m_scale.z
            >> objectData.m_color.x >> objectData.m_color.y >> objectData.m_color.z;

        if (version >= GROUND_MAP_VERSION)
        {
            int isGroundValue = 0;
            input >> isGroundValue;
            if (isGroundValue != 0 && isGroundValue != 1)
            {
                return false;
            }
            objectData.m_isGround = isGroundValue != 0;
        }

        if (version >= MODEL_MAP_VERSION)
        {
            input >> std::quoted(objectData.m_modelPath);
        }

        if (version >= 5)
        {
            int collision = 0;
            input >> collision
                >> objectData.m_collisionCenter.x >> objectData.m_collisionCenter.y >> objectData.m_collisionCenter.z
                >> objectData.m_collisionHalfExtents.x >> objectData.m_collisionHalfExtents.y >> objectData.m_collisionHalfExtents.z;
            if (collision != 0 && collision != 1)
            {
                return false;
            }
            objectData.m_hasCollision = collision != 0;
        }

        if (!input)
        {
            return false;
        }
        if (!TryParseMapObjectType(typeName, objectData.m_type))
        {
            return false;
        }
        if (!IsValidObject(objectData))
        {
            return false;
        }
        if (restoredMap.m_objects.size() >= maximumObjects) { return false; }
        restoredMap.m_objects.push_back(std::move(objectData));
    }

    // 途中の要素が不正だった場合に元のマップを壊さないよう、最後にまとめて反映します。
    _mapData = std::move(restoredMap);
    return true;
}

// ローカル編集用マップを既存のファイル解決規則で読み込みます。
bool MapDataSerializer::Load(const std::string& _filePath, MapData& _mapData)
{
    std::ifstream input(DataPathResolver::Resolve(_filePath));
    return ParseMapStream(input, _mapData, (std::numeric_limits<std::size_t>::max)());
}

// 配信データは書込み前にサイズ・ヘッダー・要素数と既存の厳格な要素検査を通します。
bool MapDataSerializer::ParseDownloaded(std::string_view bytes, MapData& map)
{
    if (bytes.empty() || bytes.size()>256*1024 || !bytes.starts_with("HKMAP ") || bytes.find('\0')!=std::string_view::npos) { return false; }
    std::istringstream input{std::string(bytes)};
    return ParseMapStream(input,map,1024) && !map.m_objects.empty();
}

bool MapDataSerializer::Save(const std::string& _filePath, const MapData& _mapData)
{
    if (_mapData.m_name.empty())
    {
        return false;
    }
    for (const MapObjectData& objectData : _mapData.m_objects)
    {
        if (!IsValidObject(objectData))
        {
            return false;
        }
    }

    const std::filesystem::path outputPath = DataPathResolver::Resolve(_filePath);
    if (outputPath.has_parent_path())
    {
        std::error_code errorCode;
        std::filesystem::create_directories(outputPath.parent_path(), errorCode);
        if (errorCode)
        {
            return false;
        }
    }

    std::ofstream output(outputPath, std::ios::trunc);
    if (!output)
    {
        return false;
    }

    output << "HKMAP " << MAP_VERSION << '\n';
    output << "map_name " << std::quoted(_mapData.m_name) << '\n';
    int shadowEnabledValue = 0;
    if (_mapData.m_lighting.m_isShadowEnabled)
    {
        shadowEnabledValue = 1;
    }
    output << "lighting "
        << _mapData.m_lighting.m_direction.x << ' '
        << _mapData.m_lighting.m_direction.y << ' '
        << _mapData.m_lighting.m_direction.z << ' '
        << _mapData.m_lighting.m_color.x << ' '
        << _mapData.m_lighting.m_color.y << ' '
        << _mapData.m_lighting.m_color.z << ' '
        << _mapData.m_lighting.m_intensity << ' '
        << _mapData.m_lighting.m_ambientColor.x << ' '
        << _mapData.m_lighting.m_ambientColor.y << ' '
        << _mapData.m_lighting.m_ambientColor.z << ' '
        << _mapData.m_lighting.m_ambientIntensity << ' '
        << _mapData.m_lighting.m_specularPower << ' '
        << _mapData.m_lighting.m_specularIntensity << ' '
        << shadowEnabledValue << '\n';
    output << std::setprecision(9);
    for (const MapObjectData& objectData : _mapData.m_objects)
    {
        int groundValue = 0;
        if (objectData.m_isGround)
        {
            groundValue = 1;
        }
        int collisionValue = 0;
        if (objectData.m_hasCollision)
        {
            collisionValue = 1;
        }
        output << "object " << std::quoted(objectData.m_name) << ' ' << ToString(objectData.m_type) << ' '
            << objectData.m_position.x << ' ' << objectData.m_position.y << ' ' << objectData.m_position.z << ' '
            << objectData.m_rotationDegrees.x << ' ' << objectData.m_rotationDegrees.y << ' ' << objectData.m_rotationDegrees.z << ' '
            << objectData.m_scale.x << ' ' << objectData.m_scale.y << ' ' << objectData.m_scale.z << ' '
            << objectData.m_color.x << ' ' << objectData.m_color.y << ' ' << objectData.m_color.z << ' '
            << groundValue << ' '
            << std::quoted(objectData.m_modelPath) << ' ' << collisionValue << ' '
            << objectData.m_collisionCenter.x << ' ' << objectData.m_collisionCenter.y << ' ' << objectData.m_collisionCenter.z << ' '
            << objectData.m_collisionHalfExtents.x << ' ' << objectData.m_collisionHalfExtents.y << ' ' << objectData.m_collisionHalfExtents.z << '\n';
    }

    return output.good();
}


