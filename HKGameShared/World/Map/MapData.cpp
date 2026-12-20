#include "MapData.h"
#include "HKGameShared/Physics/PlayerBody.h"
#include <bit>

std::uint64_t CalculateMapFingerprint(const MapData& _mapData)
{
    std::uint64_t hash = 14695981039346656037ULL;
    const auto byte = [&](std::uint8_t _value) {
        hash = (hash ^ _value) * 1099511628211ULL;
    };
    const auto word = [&](std::uint32_t _value) {
        // 端末のバイト順に依存しないよう、下位バイトから順に加えます。
        for (unsigned shift = 0; shift < 32; shift += 8)
        {
            byte(static_cast<std::uint8_t>(_value >> shift));
        }
    };
    const auto number = [&](float _value) {
        // +0と-0は同じ座標なので、ハッシュにも同じビット列を使います。
        if (_value == 0.0f)
        {
            _value = 0.0f;
        }
        word(std::bit_cast<std::uint32_t>(_value));
    };
    const auto vector = [&](const Vector3& _value) {
        number(_value.x);
        number(_value.y);
        number(_value.z);
    };
    const auto text = [&](const std::string& _value) {
        word(static_cast<std::uint32_t>(_value.size()));
        for (unsigned char c : _value)
        {
            byte(c);
        }
    };
    text(_mapData.m_name);
    number(PlayerBody::GetRadius());
    number(PlayerBody::GetHalfHeight());
    word(static_cast<std::uint32_t>(_mapData.m_objects.size()));
    for (const auto& object : _mapData.m_objects)
    {
        text(object.m_name);
        byte(static_cast<std::uint8_t>(object.m_type));
        vector(object.m_position);
        vector(object.m_rotationDegrees);
        vector(object.m_scale);
        vector(object.m_color);
        byte(object.m_isGround);
        byte(object.m_hasCollision);
        vector(object.m_collisionCenter);
        vector(object.m_collisionHalfExtents);
        text(object.m_modelPath);
    }
    // 0は未指定を表す予約値なので、計算結果が0のときだけ避けます。
    if (hash == 0)
    {
        return 1;
    }
    return hash;
}


const char* ToString(MAP_OBJECT_TYPE _type)
{
    switch (_type)
    {
    case MAP_OBJECT_TYPE::BOX: return "Box";
    case MAP_OBJECT_TYPE::SPHERE: return "Sphere";
    case MAP_OBJECT_TYPE::CYLINDER: return "Cylinder";
    case MAP_OBJECT_TYPE::CONE: return "Cone";
    case MAP_OBJECT_TYPE::PLAYER_SPAWN: return "PlayerSpawn";
    case MAP_OBJECT_TYPE::MODEL: return "Model";
    default: return "Unknown";
    }
}

bool TryParseMapObjectType(const std::string& _text, MAP_OBJECT_TYPE& _type)
{
    if (_text == "Box")
    {
        _type = MAP_OBJECT_TYPE::BOX;
    }
    else if (_text == "Sphere")
    {
        _type = MAP_OBJECT_TYPE::SPHERE;
    }
    else if (_text == "Cylinder")
    {
        _type = MAP_OBJECT_TYPE::CYLINDER;
    }
    else if (_text == "Cone")
    {
        _type = MAP_OBJECT_TYPE::CONE;
    }
    else if (_text == "PlayerSpawn")
    {
        _type = MAP_OBJECT_TYPE::PLAYER_SPAWN;
    }
    else if (_text == "Model")
    {
        _type = MAP_OBJECT_TYPE::MODEL;
    }
    else
    {
        // 未知の名前では、呼び出し側が持つ種別を変更しません。
        return false;
    }
    return true;
}


