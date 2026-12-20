#pragma once
#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include "MapData.h"
#include "MapDataSerializer.h"
#include "MapDownloadCache.h"
#include "08-Platform/DataPathResolver.h"

namespace MapCatalog
{
struct Entry
{
    const char* m_name;
    const char* m_path;
};
inline constexpr std::array<Entry, 11> Entries{{{"Copper Yard", "Data/Maps/CopperYard.hkmap"},
                                               {"Solstice Court", "Data/Maps/SolsticeCourt.hkmap"},
                                               {"Copper Yard Wide", "Data/Maps/CopperYardWide.hkmap"},
                                               {"Solstice Court Wide", "Data/Maps/SolsticeCourtWide.hkmap"},
                                               {"Meridian Research", "Data/Maps/MeridianResearch.hkmap"},
                                               {"Crosswind Terminal", "Data/Maps/CrosswindTerminal.hkmap"},
                                               {"Copper Basin 100", "Data/Maps/CopperBasin100.hkmap"},
                                               {"Ember Ravine", "Data/Maps/EmberRavine.hkmap"},
                                               {"Tidal Terrace", "Data/Maps/TidalTerrace.hkmap"},
                                               {"Shale Delta 100", "Data/Maps/ShaleDelta100.hkmap"},
                                               {"Default", "Data/Maps/Default.hkmap"}}};
inline const char* Label(std::string_view _path)
{
    for (const auto& entry : Entries)
    {
        if (_path == entry.m_path)
        {
            return entry.m_name;
        }
    }
    return "Custom map";
}
// 切り替え前に内容とモデルを確認します。失敗した場合は実行中のマップを切り替えません。
inline bool Load(const std::string& _path, MapData& _map, std::string& _error)
{
    const bool isLoaded = MapDataSerializer::Load(_path, _map);
    if (!isLoaded || _map.m_objects.empty())
    {
        _error = "Could not read map: " + _path;
        return false;
    }
    for (const auto& object : _map.m_objects)
    {
        if (object.m_type == MAP_OBJECT_TYPE::MODEL)
        {
            std::error_code ec;
            bool isModelAvailable = false;
            if (!object.m_modelPath.empty())
            {
                isModelAvailable = std::filesystem::is_regular_file(DataPathResolver::Resolve(object.m_modelPath), ec);
            }
            if (!isModelAvailable)
            {
                _error = "Missing model: " + object.m_modelPath;
                return false;
            }
        }
    }
    _error.clear();
    return true;
}
// 通信で指定された識別値から選べるのは、ローカルに用意した一覧内のマップだけです。
inline std::string FindByFingerprint(std::uint64_t _fingerprint)
{
    if (_fingerprint == 0)
    {
        return {};
    }
    for (const auto& entry : Entries)
    {
        MapData map;
        std::string error;
        const bool isLoaded = Load(entry.m_path, map, error);
        if (isLoaded && CalculateMapFingerprint(map) == _fingerprint)
        {
            return entry.m_path;
        }
    }
    return MapDownloadCache::Find(_fingerprint);
}
} // namespace MapCatalog
