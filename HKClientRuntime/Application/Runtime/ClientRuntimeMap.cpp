#include "ClientRuntime.h"
#include "ClientRuntimeConstants.h"
#include <algorithm>
#include <cmath>
#include "02-Debug/Logger.h"
#include "HKGameShared/World/Map/MapCatalog.h"
#include "HKGameShared/World/Map/MapDataSerializer.h"
#include "08-Platform/DataPathResolver.h"
#include "11-Component/02-Renderer/BoxRendererComponent.h"
#include "11-Component/02-Renderer/SphereRendererComponent.h"
#include "11-Component/02-Renderer/ConeRendererComponent.h"
#include "11-Component/02-Renderer/CylinderRendererComponent.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"
#include "13-Render/Core/Model.h"

// マップ変更要求と読込・ワールドオブジェクトの生成。
using ClientRuntimeConstants::DEGREES_TO_RADIANS;

bool ClientRuntime::CanChangeMap() const
{
    // 接続中や素材の準備中は、通信相手と照合するマップを差し替えません。
    if (!m_isFrontendEnabled || m_frontendScene == CLIENT_FRONTEND_SCENE::GAME
        || m_isPreparingPlayerAssets || m_pendingFrontendAction == FRONTEND_ACTION::JOIN)
    {
        return false;
    }
    return !m_connection || m_connection->GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED;
}

bool ClientRuntime::RequestMapChange(const std::string& _path)
{
    if (!CanChangeMap())
    {
        return false;
    }
    CancelMapChange();
    MapData candidate;
    std::string error;
    if (!MapCatalog::Load(_path, candidate, error))
    {
        m_mapStatus = error;
        return false;
    }
    m_pendingMap = std::move(candidate);
    m_pendingMapPath = _path;
    m_mapLoadIndex = 0;
    m_mapStatus = "Loading " + std::string(MapCatalog::Label(_path)) + "...";
    return true;
}

void ClientRuntime::CancelMapChange()
{
    const bool wasLoading = m_pendingMap.has_value();
    for (const auto id : m_stagedMapObjectIds)
    {
        m_world.DestroyObject(id);
    }
    m_stagedMapObjectIds.clear();
    m_world.DestroyObjectProcess();
    m_pendingMap.reset();
    m_pendingMapPath.clear();
    m_mapLoadIndex = 0;
    m_rejoinAfterMapChange = false;
    if (wasLoading)
    {
        m_mapStatus = "Map loading cancelled. Previous map retained.";
    }
}

void ClientRuntime::AdvanceMapChange()
{
    if (!m_pendingMap)
    {
        return;
    }
    if (!CanChangeMap())
    {
        CancelMapChange();
        return;
    }
    // フレームの長い停止を避けるため、メインスレッドで最大8個ずつ準備します。
    const auto end = (std::min)(m_mapLoadIndex + 8, m_pendingMap->m_objects.size());
    for (; m_mapLoadIndex < end; ++m_mapLoadIndex)
    {
        const auto& data = m_pendingMap->m_objects[m_mapLoadIndex];
        if (data.m_type == MAP_OBJECT_TYPE::PLAYER_SPAWN)
        {
            continue;
        }
        const auto id = CreateMapObject(data, true, true, m_world);
        if (!IsValidObjectId(id))
        {
            const auto error = "Map model could not be loaded: " + data.m_modelPath;
            CancelMapChange();
            m_mapStatus = error;
            if (m_isRejoining)
            {
                m_frontendStatus = "前の試合のマップを準備できません。";
                FailLobbyBattleJoin();
            }
            return;
        }
        m_stagedMapObjectIds.push_back(id);
    }
    if (m_mapLoadIndex < m_pendingMap->m_objects.size())
    {
        return;
    }
    // 全対象の準備が成功するまで以前のマップを保持し、ここでまとめて切り替えます。
    const bool rejoin = m_rejoinAfterMapChange;
    m_simulation.LoadStaticField(*m_pendingMap);
    m_renderSystem.SetSceneLighting(m_pendingMap->m_lighting);
    m_mapFingerprint = CalculateMapFingerprint(*m_pendingMap);
    m_hudSystem.SetMapTerrain(*m_pendingMap);
    for (const auto id : m_mapObjectIds)
    {
        m_world.DestroyObject(id);
    }
    m_world.DestroyObjectProcess();
    m_mapObjectIds = std::move(m_stagedMapObjectIds);
    m_stagedMapObjectIds.clear();
    for (const auto id : m_mapObjectIds)
    {
        if (auto* object = m_world.FindObject(id))
        {
            if (auto* renderer = object->GetComponent<RendererComponent>())
            {
                renderer->SetEnabled(true);
            }
        }
    }
    RebuildMapOcclusion();
    m_mapFilePath = std::move(m_pendingMapPath);
    m_mapName = m_pendingMap->m_name;
    m_pendingMap.reset();
    m_mapLoadIndex = 0;
    m_rejoinAfterMapChange = false;
    if (m_connection)
    {
        m_connection->SetExpectedMapFingerprint(m_mapFingerprint);
    }
    m_mapStatus = "Ready: " + m_mapName;
    if (rejoin)
    {
        if (m_lobby)
        {
            m_lobbyJoinPending = !m_lobbyAssignment.matchId.empty();
        }
        m_pendingFrontendAction = FRONTEND_ACTION::JOIN;
    }
}

// マップ要素を生成し、配置後に静的なプリミティブの描画境界を確定します。
ObjectId ClientRuntime::CreateMapObject(const MapObjectData& _data, bool _strict, bool _hidden, GameWorld& world)
{
    auto* object = world.CreateObject();
    if (!object)
    {
        return INVALID_OBJECT_ID;
    }
    object->SetName(_data.m_name);
    object->SetReplicationEnabled(false);
    RendererComponent* renderer = nullptr;
    if (!m_isHeadless)
    {
        switch (_data.m_type)
        {
        case MAP_OBJECT_TYPE::BOX:
            renderer = object->AddComponent<BoxRendererComponent>();
            break;
        case MAP_OBJECT_TYPE::SPHERE:
            renderer = object->AddComponent<SphereRendererComponent>();
            break;
        case MAP_OBJECT_TYPE::CYLINDER:
            renderer = object->AddComponent<CylinderRendererComponent>();
            break;
        case MAP_OBJECT_TYPE::CONE:
            renderer = object->AddComponent<ConeRendererComponent>();
            break;
        case MAP_OBJECT_TYPE::MODEL: {
            auto* model = object->AddComponent<ModelRendererComponent>();
            bool isModelLoaded = false;
            if (model)
            {
                isModelLoaded = model->Load(_data.m_modelPath, 1.0f, true, false, true, PlayerAnimationResolver::PLAYER_CLIP_NAMES);
            }
            if (isModelLoaded)
            {
                renderer = model;
            }
            if (!renderer && !_strict)
            {
                renderer = object->AddComponent<BoxRendererComponent>();
            }
            break;
        }
        default:
            break;
        }
    }
    if (!m_isHeadless && !renderer)
    {
        world.DestroyObject(object->GetId());
        world.DestroyObjectProcess();
        return INVALID_OBJECT_ID;
    }
    if (renderer)
    {
        renderer->SetColor(_data.m_color.x, _data.m_color.y, _data.m_color.z);
        renderer->SetEnabled(!_hidden);
    }
    object->GetTransform().m_position = _data.m_position;
    object->GetTransform().m_rotation = Quaternion::CreateFromYawPitchRoll(_data.m_rotationDegrees.y * DEGREES_TO_RADIANS,
                                                                         _data.m_rotationDegrees.x * DEGREES_TO_RADIANS,
                                                                         _data.m_rotationDegrees.z * DEGREES_TO_RADIANS);
    object->GetTransform().m_scale = _data.m_scale;
    if (renderer && !dynamic_cast<ModelRendererComponent*>(renderer))
    {
        renderer->CacheStaticUnitBounds();
    }
    object->SetUpdateEnabled(false);
    object->SetFixedUpdateEnabled(false);
    return object->GetId();
}

void ClientRuntime::LoadMapObjects()
{
    m_nametagOcclusion.Clear();
    m_wallOcclusion.Clear();
    MapData map;
    if (m_mapFilePath.empty())
    {
        return;
    }
    if (!MapDataSerializer::Load(m_mapFilePath, map))
    {
        return;
    }
    m_mapFingerprint = CalculateMapFingerprint(map);
    m_hudSystem.SetMapTerrain(map);
    m_mapName = map.m_name;
    m_renderSystem.SetSceneLighting(map.m_lighting);
    m_simulation.LoadStaticField(map);
    for (const auto& data : map.m_objects)
    {
        if (data.m_type != MAP_OBJECT_TYPE::PLAYER_SPAWN)
        {
            const auto id = CreateMapObject(data, false, false, m_world);
            if (IsValidObjectId(id))
            {
                m_mapObjectIds.push_back(id);
            }
        }
    }
    RebuildMapOcclusion();
}

/** @brief 描画済みマップの遮蔽キャッシュを返します。 @return ネームタグ専用の読み取り専用キャッシュです。 */
const NametagOcclusion& ClientRuntime::GetNametagOcclusion() const
{
    return m_nametagOcclusion;
}

/** @brief 可視のマップ描画物から遮蔽形状を再構築します。
 * @note 装飾も視界を遮ります。移動用の衝突中心・半径・有効フラグは参照しません。 */
void ClientRuntime::RebuildMapOcclusion()
{
    std::vector<DirectX::BoundingOrientedBox> boxes;
    boxes.reserve(m_mapObjectIds.size());
    std::vector<DirectX::BoundingOrientedBox> solidWalls;
    for (const auto id : m_mapObjectIds)
    {
        const GameObject* object = m_world.FindObject(id);
        const auto* renderer = object ? object->GetComponent<RendererComponent>() : nullptr;
        if (renderer == nullptr || !renderer->IsEnabled() || renderer->GetColor().w <= 0.0f)
        {
            continue;
        }
        DirectX::BoundingBox localBounds({ 0.0f, 0.0f, 0.0f }, { 0.5f, 0.5f, 0.5f });
        if (const auto* modelRenderer = object->GetComponent<ModelRendererComponent>();
            modelRenderer != nullptr && modelRenderer->GetModel())
        {
            const Model& model = *modelRenderer->GetModel();
            if (!model.HasBounds())
            {
                continue;
            }
            DirectX::BoundingBox::CreateFromPoints(localBounds,
                DirectX::XMLoadFloat3(&model.GetBoundsMin()), DirectX::XMLoadFloat3(&model.GetBoundsMax()));
            // 表示補正を先に外接AABBへ反映し、非一様スケールによるせん断も包含します。
            DirectX::BoundingBox presentedBounds;
            localBounds.Transform(presentedBounds,
                ModelPresentationMath::MakeMatrix(modelRenderer->GetPresentation(), model.GetScaleBase()));
            localBounds = presentedBounds;
        }
        const Transform& transform = object->GetTransform();
        DirectX::BoundingOrientedBox box;
        const auto rotation = DirectX::XMLoadFloat4(&transform.m_rotation);
        const auto scaledCenter = DirectX::XMVectorMultiply(DirectX::XMLoadFloat3(&localBounds.Center),
            DirectX::XMLoadFloat3(&transform.m_scale));
        DirectX::XMStoreFloat3(&box.Center, DirectX::XMVectorAdd(
            DirectX::XMVector3Rotate(scaledCenter, rotation), DirectX::XMLoadFloat3(&transform.m_position)));
        box.Extents = { std::abs(transform.m_scale.x) * localBounds.Extents.x,
            std::abs(transform.m_scale.y) * localBounds.Extents.y,
            std::abs(transform.m_scale.z) * localBounds.Extents.z };
        box.Orientation = transform.m_rotation;
        // 面モデルは一軸の半径が0でも描画されるため、線や点だけを除外します。
        const int positiveAxes = static_cast<int>(box.Extents.x > 0.0f)
            + static_cast<int>(box.Extents.y > 0.0f) + static_cast<int>(box.Extents.z > 0.0f);
        if (box.Extents.x >= 0.0f && box.Extents.y >= 0.0f && box.Extents.z >= 0.0f && positiveAxes >= 2)
        {
            boxes.push_back(box);
            // メッシュや曲面の外接箱は穴を塞ぐため、モデルの遮蔽には実際の不透明な箱だけを使います。
            if (dynamic_cast<const BoxRendererComponent*>(renderer) && renderer->GetColor().w >= 1.f)
                solidWalls.push_back(box);
        }
    }
    m_nametagOcclusion.Build(std::move(boxes));
    m_wallOcclusion.Build(std::move(solidWalls));
}

// 接続時に通知された指紋に一致するマップが手元にあれば、読み込み後に1回だけ参加を再試行する。
bool ClientRuntime::TryFollowServerMap()
{
    if (!m_connection || m_autoMapRetries != 0 || m_pendingFrontendAction != FRONTEND_ACTION::NONE)
    {
        return false;
    }
    const auto fingerprint = m_connection->GetServerMapFingerprint();
    if (fingerprint == 0 || fingerprint == m_mapFingerprint)
    {
        return false;
    }
    const auto path = MapCatalog::FindByFingerprint(fingerprint);
    if (path.empty())
    {
        return false;
    }
    // 次の参加でソケットや再送キューを作り直す前に、今回の拒否応答のACKを完了させます。
    DrainReliable();
    EndFrontendSession();
    if (!RequestMapChange(path))
    {
        return false;
    }
    ++m_autoMapRetries;
    m_rejoinAfterMapChange = true;
    m_frontendStatus = "Loading the server's map before reconnecting.";
    return true;
}
