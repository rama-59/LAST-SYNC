#pragma once

#include "06-World/Transform.h"
#include "10-Resource/ClipAttachmentStore.h"

// 編集状態を持たない変換・検索処理と、複数の編集機能で共有する境界値。
namespace AnimationEditorDetail
{
    inline constexpr float PRESENTATION_SCALE_MIN = 0.001f;
    inline constexpr float PRESENTATION_SCALE_MAX = 200.0f;
    inline constexpr float PRESENTATION_SCALE_DRAG_SPEED = 0.01f;
    inline constexpr float POSITION_OFFSET_DRAG_SPEED = 0.01f;
    inline constexpr const char* DEFAULT_WEAPON_MODEL_PATH =
        "Data/Models/Guns/ak74m/AK74.fbx";
    DirectX::XMMATRIX MakeWorldMatrix(const Transform& _transform);
    DirectX::XMFLOAT3 TransformBonePosition(
        const DirectX::SimpleMath::Matrix& _globalPose,
        const DirectX::XMMATRIX& _modelMatrix);
    std::string NormalizeClipName(const std::string& _clipName);
    ClipAttachmentSetting* FindClipAttachmentSetting(
        std::vector<ClipAttachmentSetting>& _settings,
        const std::string& _clipName);
}
