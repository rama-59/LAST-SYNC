#include "AnimationEditorSystemInternal.h"

#include <algorithm>
#include <cctype>

namespace AnimationEditorDetail
{
    // Transformから行優先のワールド行列を作成する関数
    DirectX::XMMATRIX MakeWorldMatrix(const Transform& _transform)
    {
        const DirectX::SimpleMath::Matrix worldMatrix = DirectX::SimpleMath::Matrix::CreateScale(_transform.m_scale)
            * DirectX::SimpleMath::Matrix::CreateFromQuaternion(_transform.m_rotation)
            * DirectX::SimpleMath::Matrix::CreateTranslation(_transform.m_position);
        return DirectX::XMLoadFloat4x4(&worldMatrix);
    }

    // グローバルボーン行列の平行移動成分をワールド座標へ変換する関数
    DirectX::XMFLOAT3 TransformBonePosition(
        const DirectX::SimpleMath::Matrix& _globalPose,
        const DirectX::XMMATRIX& _modelMatrix)
    {
        const DirectX::XMVECTOR localPosition = DirectX::XMVectorSet(
            _globalPose._41, _globalPose._42, _globalPose._43, 1.0f);
        DirectX::XMFLOAT3 worldPosition{};
        DirectX::XMStoreFloat3(
            &worldPosition,
            DirectX::XMVector3TransformCoord(localPosition, _modelMatrix));
        return worldPosition;
    }

    // クリップ名を大文字小文字を区別しない比較用文字列へ変換する関数
    std::string NormalizeClipName(const std::string& _clipName)
    {
        std::string normalized = _clipName;
        std::transform(normalized.begin(), normalized.end(), normalized.begin(),
            [](unsigned char _character)
            {
                return static_cast<char>(std::tolower(_character));
            });
        return normalized;
    }

    // クリップ名が同じ設定を検索する関数
    ClipAttachmentSetting* FindClipAttachmentSetting(
        std::vector<ClipAttachmentSetting>& _settings,
        const std::string& _clipName)
    {
        const std::string normalizedClipName = NormalizeClipName(_clipName);
        const auto found = std::find_if(
            _settings.begin(), _settings.end(),
            [&normalizedClipName](const ClipAttachmentSetting& _setting)
            {
                return NormalizeClipName(_setting.m_clipName) == normalizedClipName;
            });
        if (found == _settings.end())
        {
            return nullptr;
        }
        return &*found;
    }
}
