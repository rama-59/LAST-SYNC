#pragma once

#include "03-Math/Vector.h"
#include "13-Render/Core/SceneLighting.h"

#include <cstdint>
#include <string>
#include <vector>

/**
 * @brief マップエディタで配置可能な要素種別です。
 */
enum class MAP_OBJECT_TYPE : std::uint8_t
{
    BOX = 0,
    SPHERE = 1,
    CYLINDER = 2,
    CONE = 3,
    PLAYER_SPAWN = 4,
    MODEL = 5
};

/**
 * @brief マップへ配置する1要素の保存データです。
 */
struct MapObjectData
{
    std::string m_name = "MapObject"; //!< エディタ上で表示する名前です。
    MAP_OBJECT_TYPE m_type = MAP_OBJECT_TYPE::BOX; //!< プリミティブまたはスポーンの種別です。
    Vector3 m_position{ 0.0f, 0.0f, 0.0f }; //!< ワールド位置です。
    Vector3 m_rotationDegrees{ 0.0f, 0.0f, 0.0f }; //!< 編集用のXYZオイラー角です。
    Vector3 m_scale{ 1.0f, 1.0f, 1.0f }; //!< 拡大率です。
    Vector3 m_color{ 0.7f, 0.7f, 0.7f }; //!< 描画色です。
    bool m_isGround = true; //!< Playerが接地して歩行できる面として扱う場合はtrueです。
    std::string m_modelPath; //!< Model要素が読み込むモデルファイルのパスです。
    bool m_hasCollision = true; //!< 装飾はfalse。移動と射線の両方から除外します。
    Vector3 m_collisionCenter{}; //!< 拡大・回転前のローカル衝突中心です。
    Vector3 m_collisionHalfExtents{ 0.5f, 0.5f, 0.5f }; //!< ローカルOBB半径。モデルの境界も明示できます。
};

/**
 * @brief 1ステージ分の編集可能なマップデータです。
 */
struct MapData
{
    std::string m_name = "DefaultMap"; //!< マップ名です。
    SceneLighting m_lighting; //!< マップ全体のライティング設定です。
    std::vector<MapObjectData> m_objects; //!< 配置要素一覧です。
};

/**
 * @brief MapObjectTypeを保存用文字列へ変換します。
 * @param[in] _type 変換する種別です。
 * @return 保存用文字列です。
 */
const char* ToString(MAP_OBJECT_TYPE _type);

/** @brief 読み込んだマップとプレイヤー寸法の互換性識別値。認証用途ではありません。 */
std::uint64_t CalculateMapFingerprint(const MapData& _mapData);

/**
 * @brief 保存用文字列をMapObjectTypeへ変換します。
 * @param[in] _text 変換する文字列です。
 * @param[out] _type 変換結果の出力先です。
 * @return 変換に成功した場合はtrueを返します。
 */
bool TryParseMapObjectType(const std::string& _text, MAP_OBJECT_TYPE& _type);


