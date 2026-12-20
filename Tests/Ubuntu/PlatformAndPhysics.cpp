#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include "01-Core/UserId.h"
#include "03-Math/Quaternion.h"
#include "10-Resource/JsonStoreSupport.h"
#include "HKGameShared/Physics/StaticFieldCollision.h"
#include "HKGameShared/World/Map/MapData.h"
#include "HKGameShared/World/LagCompensation.h"

namespace
{
    void Require(bool _condition, const char* _message)
    {
        if (!_condition)
        {
            throw std::runtime_error(_message);
        }
    }
    bool Near(float _left, float _right) { return std::abs(_left - _right) < 0.001f; }
}

int main(int _argc, char** _argv)
{
    Require(_argc == 2, "Supply a temporary directory for the storage test");
    PlayerBody::Reset();
    Quaternion rotation = Quaternion::CreateFromYawPitchRoll(DirectX::XM_PIDIV2, 0, 0);
    rotation.Normalize();
    const Vector3 rotated = Vector3::Transform({0, 0, 1}, rotation);
    Require(Near(rotated.x, 1) && Near(rotated.z, 0), "Yaw convention changed");
    Quaternion inverse;
    rotation.Inverse(inverse);
    Require(Vector3::DistanceSquared(Vector3::Transform(rotated, inverse), {0, 0, 1}) < 0.00001f,
        "Inverse rotation changed");

    MapData map;
    // FNV-1a over the documented little-endian field bytes of an empty default map.
    Require(CalculateMapFingerprint(map) == 9247986160912227240ULL, "Map fingerprint bytes changed");
    MapObjectData floor;
    floor.m_position = {0, -0.5f, 0};
    floor.m_scale = {20, 1, 20};
    map.m_objects.push_back(floor);
    StaticFieldCollision field;
    field.Build(map);
    Require(field.GetColliderCount() == 1, "Floor collider missing");
    const PlayerMovementCollisionResult landing = field.ResolvePlayerMovementWithState({0, 1.1f, 0}, {0, -0.2f, 0});
    Require(landing.m_isGrounded && Near(landing.m_position.y, 1.0f), "Capsule did not land on the floor");

    map.m_objects.clear();
    MapObjectData wall;
    wall.m_scale = {1, 10, 10};
    wall.m_rotationDegrees.y = 90;
    map.m_objects.push_back(wall);
    field.Build(map);
    const Vector3 blocked = field.ResolvePlayerMovement({0, 0, -1}, {0, 0, 0.3f});
    Require(blocked.z < -0.89f, "Rotated wall did not block the capsule");

    PlayerHistory history;
    history.Record(3, {10, {0, 0, 5}, 0, 1, true});
    history.Record(3, {12, {4, 0, 5}, 0, 1, true});
    PlayerHistorySample midpoint;
    bool isMidpointValid = history.SampleAt(3, 11, midpoint);
    if (isMidpointValid)
    {
        isMidpointValid = Near(midpoint.m_position.x, 2);
    }
    Require(isMidpointValid, "Rewind interpolation changed");
    const LagCompensationHit hit = LagCompensation::RaycastPlayers({0, 0, 0}, {0, 0, 1}, 10, history, 10, 2);
    Require(hit.m_isHit && hit.m_targetClientId == 3, "Rewound target should be hit");
    Require(!LagCompensation::RaycastPlayers({0, 0, 0}, {0, 0, 1}, 10, history, 12, 2).m_isHit,
        "Present target should miss");
    Require(!LagCompensation::RaycastPlayers({0, 0, 0}, {0, 0, 1}, 10, history, 10, 3).m_isHit,
        "Shooter must be excluded");
    history.Record(3, {14, {20, 0, 5}, 0, 2, true});
    bool isRespawnSampleValid = history.SampleAt(3, 13, midpoint);
    if (isRespawnSampleValid)
    {
        isRespawnSampleValid = Near(midpoint.m_position.x, 20) && midpoint.m_spawnEpoch == 2;
    }
    Require(isRespawnSampleValid,
        "Rewind must not interpolate between respawns");

    const UserId first = UserIdUtility::Create();
    const UserId second = UserIdUtility::Create();
    UserId restored;
    bool isRoundTripValid = UserIdUtility::IsValid(first) && first != second;
    if (isRoundTripValid)
    {
        isRoundTripValid = UserIdUtility::Parse(UserIdUtility::ToString(first), restored);
    }
    if (isRoundTripValid)
    {
        isRoundTripValid = restored == first;
    }
    Require(isRoundTripValid,
        "Linux UUID generation/round-trip failed");
    const std::filesystem::path path = std::filesystem::path(_argv[1]) / "settings.json";
    Require(JsonStoreSupport::WriteAtomically(path, "{\"value\":1}"), "Initial atomic save failed");
    Require(JsonStoreSupport::WriteAtomically(path, "{\"value\":2}"), "Replacement atomic save failed");
    std::ifstream file(path);
    const std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    Require(content == "{\"value\":2}", "Replacement file is incomplete");
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(path.parent_path()))
    {
        Require(entry.path() == path, "Temporary save file was left behind");
    }
    std::cout << "PASS platform/physics: rotation, fingerprint, capsule/floor/rotated-wall, rewind, UUID, atomic save\n";
}
