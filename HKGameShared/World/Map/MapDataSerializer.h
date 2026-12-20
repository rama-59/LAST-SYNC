#pragma once

#include <string>
#include <string_view>

struct MapData;

/**
 * @brief MapDataのファイル入出力を提供します。
 */
namespace MapDataSerializer
{
    /**
     * @brief マップファイルを読み込みます。
     * @param[in] _filePath 読み込むファイルパスです。
     * @param[out] _mapData 読み込んだマップの出力先です。
     * @return 読み込みに成功した場合はtrueを返します。
     */
    bool Load(const std::string& _filePath, MapData& _mapData);

    // In: 最大256KBのマップ本文。Out: パース済みマップ。取得データの要素数を1024以下に制限します。
    bool ParseDownloaded(std::string_view bytes, MapData& map);

    /**
     * @brief マップファイルを保存します。
     * @param[in] _filePath 保存先のファイルパスです。
     * @param[in] _mapData 保存するマップです。
     * @return 保存に成功した場合はtrueを返します。
     */
    bool Save(const std::string& _filePath, const MapData& _mapData);
}


