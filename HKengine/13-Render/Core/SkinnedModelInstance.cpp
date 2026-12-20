#include "SkinnedModelInstance.h"

#include <algorithm>
#include <cmath>
#include <string_view>

#include "02-Debug/Logger.h"
#include "DirectX.h"
#include "ModelSkinning.h"
#include "03-Math/RotationMath.h"

namespace
{
    /** @brief 単位行列を静的定数への外部参照なしで生成します。 */
    DirectX::SimpleMath::Matrix MakeIdentityMatrix()
    {
        return { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    }

    /** @brief SRT成分から行優先のローカル行列を合成します。 */
    DirectX::SimpleMath::Matrix ComposeLocalMatrix(
        const DirectX::SimpleMath::Vector3& _scale,
        const DirectX::SimpleMath::Quaternion& _rotation,
        const DirectX::SimpleMath::Vector3& _translation)
    {
        return DirectX::SimpleMath::Matrix::CreateScale(_scale)
            * DirectX::SimpleMath::Matrix::CreateFromQuaternion(_rotation)
            * DirectX::SimpleMath::Matrix::CreateTranslation(_translation);
    }

    /** @brief Mixamoの上半身ボーン名からPitch分配率を取得します。 @param[in] _boneName 確認するボーン名です。 @return 対象外なら0、対象なら分配率です。 */
    float GetUpperBodyAimWeight(std::string_view _boneName)
    {
        constexpr std::string_view MIXAMO_PREFIX = "mixamorig:";
        if (_boneName.starts_with(MIXAMO_PREFIX))
        {
            _boneName.remove_prefix(MIXAMO_PREFIX.size());
        }
        if (_boneName == "Spine")
        {
            return 0.20f;
        }
        if (_boneName == "Spine1")
        {
            return 0.30f;
        }
        if (_boneName == "Spine2")
        {
            return 0.35f;
        }
        if (_boneName == "Neck")
        {
            return 0.15f;
        }
        return 0.0f;
    }

    /** @brief ベクトルキー列を線形補間します。 */
    DirectX::SimpleMath::Vector3 SampleVector(
        const std::vector<Model::VectorKey>& _keys,
        double _timeSeconds,
        const DirectX::SimpleMath::Vector3& _fallback)
    {
        if (_keys.empty())
        {
            return _fallback;
        }
        if (_keys.size() == 1 || _timeSeconds <= _keys.front().m_timeSeconds)
        {
            return { _keys.front().m_value.x, _keys.front().m_value.y, _keys.front().m_value.z };
        }
        if (_timeSeconds >= _keys.back().m_timeSeconds)
        {
            return { _keys.back().m_value.x, _keys.back().m_value.y, _keys.back().m_value.z };
        }

        const auto upper = std::upper_bound(
            _keys.begin(), _keys.end(), _timeSeconds,
            [](double _time, const Model::VectorKey& _key) { return _time < _key.m_timeSeconds; });
        const Model::VectorKey& right = *upper;
        const Model::VectorKey& left = *(upper - 1);
        const float ratio = static_cast<float>(
            (_timeSeconds - left.m_timeSeconds) / (right.m_timeSeconds - left.m_timeSeconds));
        return DirectX::SimpleMath::Vector3::Lerp(
            { left.m_value.x, left.m_value.y, left.m_value.z },
            { right.m_value.x, right.m_value.y, right.m_value.z }, ratio);
    }

    /** @brief 回転キー列を最短経路で球面線形補間します。 */
    DirectX::SimpleMath::Quaternion SampleRotation(
        const std::vector<Model::QuaternionKey>& _keys,
        double _timeSeconds,
        const DirectX::SimpleMath::Quaternion& _fallback)
    {
        if (_keys.empty())
        {
            return _fallback;
        }
        auto makeQuaternion = [](const Model::QuaternionKey& _key)
        {
            return DirectX::SimpleMath::Quaternion(
                _key.m_value.x, _key.m_value.y, _key.m_value.z, _key.m_value.w);
        };
        if (_keys.size() == 1 || _timeSeconds <= _keys.front().m_timeSeconds)
        {
            return makeQuaternion(_keys.front());
        }
        if (_timeSeconds >= _keys.back().m_timeSeconds)
        {
            return makeQuaternion(_keys.back());
        }

        const auto upper = std::upper_bound(
            _keys.begin(), _keys.end(), _timeSeconds,
            [](double _time, const Model::QuaternionKey& _key) { return _time < _key.m_timeSeconds; });
        const Model::QuaternionKey& right = *upper;
        const Model::QuaternionKey& left = *(upper - 1);
        const float ratio = static_cast<float>(
            (_timeSeconds - left.m_timeSeconds) / (right.m_timeSeconds - left.m_timeSeconds));
        DirectX::SimpleMath::Quaternion leftRotation = makeQuaternion(left);
        DirectX::SimpleMath::Quaternion rightRotation = makeQuaternion(right);
        if (leftRotation.Dot(rightRotation) < 0.0f)
        {
            rightRotation = { -rightRotation.x, -rightRotation.y, -rightRotation.z, -rightRotation.w };
        }
        return DirectX::SimpleMath::Quaternion::Slerp(leftRotation, rightRotation, ratio);
    }
}

// 共有Modelから1体分のアニメーション状態を生成する関数
SkinnedModelInstance::SkinnedModelInstance(std::shared_ptr<const Model> _model)
    : m_model(std::move(_model))
{
    if (m_model)
    {
        const std::size_t boneCount = m_model->GetSkeleton().size();
        m_bonePalette.resize(boneCount, MakeIdentityMatrix());
        m_globalPose.resize(boneCount, MakeIdentityMatrix());
        m_globalPoseBeforeSelfCorrection.resize(boneCount, MakeIdentityMatrix());
        m_currentPoses.resize(boneCount);
        m_previousPoses.resize(boneCount);
        m_globalMatrices.resize(boneCount, MakeIdentityMatrix());
        m_boneCorrections.resize(boneCount);
        m_hasBoneCorrection.resize(boneCount, false);

        // クリップが0本のモデルでも、単位行列ではなくバインドポーズを描画します。
        const auto& skeleton = m_model->GetSkeleton();
        for (std::size_t index = 0; index < boneCount; ++index)
        {
            m_currentPoses[index].m_local = skeleton[index].m_bindLocal;
            m_currentPoses[index].m_uncorrectedLocal = skeleton[index].m_bindLocal;
        }
        BuildPalette(m_currentPoses);
    }
}

// per-instance定数バッファを破棄する関数
SkinnedModelInstance::~SkinnedModelInstance()
{
    SAFE_RELEASE(m_boneBuffer);
}

// 指定開始時刻からクリップを即時再生する関数
bool SkinnedModelInstance::PlayClip(
    const std::string& _name,
    bool _loop,
    double _startTimeSeconds,
    float _clipSpeed)
{
    const Model::AnimationClip* clip = nullptr;
    if (m_model)
    {
        clip = m_model->FindClip(_name);
    }
    if (clip == nullptr)
    {
        return false;
    }
    m_currentClip = clip;
    m_previousClip = nullptr;
    m_currentClipName = _name;
    double safeStartTimeSeconds = 0.0;
    if (std::isfinite(_startTimeSeconds))
    {
        safeStartTimeSeconds = (std::max)(_startTimeSeconds, 0.0);
    }
    m_currentTimeSeconds = NormalizeTime(*clip, safeStartTimeSeconds, _loop);
    m_currentLoop = _loop;
    m_currentClipSpeed = NormalizeClipSpeed(_clipSpeed);
    m_fadeDurationSeconds = 0.0f;
    m_fadeElapsedSeconds = 0.0f;
    Update(0.0f);
    return true;
}

// 現在クリップから指定クリップへクロスフェードする関数
bool SkinnedModelInstance::CrossFadeTo(
    const std::string& _name,
    bool _loop,
    float _seconds,
    double _startTimeSeconds,
    float _clipSpeed)
{
    if (_name == m_currentClipName)
    {
        // 通常移動とダッシュの切り替えでは再生位置を維持して速度を更新します。
        m_currentLoop = _loop;
        m_currentClipSpeed = NormalizeClipSpeed(_clipSpeed);
        return false;
    }
    const Model::AnimationClip* clip = nullptr;
    if (m_model)
    {
        clip = m_model->FindClip(_name);
    }
    if (clip == nullptr)
    {
        return false;
    }
    // ループクリップへ戻る場合は前回の再生位相を引き継ぎます。
    // 毎回0秒へ戻すと、一瞬だけ別クリップへ逃げて復帰しただけで
    // 歩行・走行ループが途中から先頭へ巻き戻って見えます。
    double safeStartTimeSeconds = 0.0;
    if (std::isfinite(_startTimeSeconds))
    {
        safeStartTimeSeconds = (std::max)(_startTimeSeconds, 0.0);
    }
    // 既存呼び出しの既定値0秒では、ループ位相の復帰を維持します。
    double resumeTimeSeconds = 0.0;
    if (_loop && safeStartTimeSeconds == 0.0)
    {
        resumeTimeSeconds = FindClipPhaseSeconds(_name);
    }
    else
    {
        resumeTimeSeconds = NormalizeTime(*clip, safeStartTimeSeconds, _loop);
    }
    StoreCurrentClipPhase();
    float safeSeconds = 0.0f;
    if (std::isfinite(_seconds))
    {
        safeSeconds = (std::max)(_seconds, 0.0f);
    }
    // 切り替え元が無い場合や遷移時間がゼロの場合は、補間せず即時再生します。
    if (m_currentClip == nullptr || safeSeconds <= 0.0f)
    {
        if (!PlayClip(_name, _loop, resumeTimeSeconds, _clipSpeed))
        {
            return false;
        }
        return true;
    }
    m_previousClip = m_currentClip;
    m_previousTimeSeconds = m_currentTimeSeconds;
    m_previousLoop = m_currentLoop;
    m_previousClipSpeed = m_currentClipSpeed;
    m_currentClip = clip;
    m_currentClipName = _name;
    m_currentTimeSeconds = resumeTimeSeconds;
    m_currentLoop = _loop;
    m_currentClipSpeed = NormalizeClipSpeed(_clipSpeed);
    m_fadeDurationSeconds = safeSeconds;
    m_fadeElapsedSeconds = 0.0f;
    return true;
}

// 再生時刻とボーン姿勢を進める関数
void SkinnedModelInstance::Update(float _deltaTime)
{
    if (m_currentClip == nullptr || !m_model)
    {
        return;
    }
    float safeDeltaTime = 0.0f;
    if (std::isfinite(_deltaTime))
    {
        safeDeltaTime = (std::max)(_deltaTime, 0.0f);
    }
    const float baseScaledDeltaTime = safeDeltaTime * m_playbackSpeed;
    m_currentTimeSeconds += baseScaledDeltaTime * m_currentClipSpeed;
    if (m_previousClip != nullptr)
    {
        m_previousTimeSeconds += baseScaledDeltaTime * m_previousClipSpeed;
        m_fadeElapsedSeconds += baseScaledDeltaTime;
    }

    EvaluatePose(
        *m_currentClip,
        NormalizeTime(*m_currentClip, m_currentTimeSeconds, m_currentLoop),
        m_currentPoses);
    if (m_previousClip != nullptr)
    {
        EvaluatePose(
            *m_previousClip,
            NormalizeTime(*m_previousClip, m_previousTimeSeconds, m_previousLoop),
            m_previousPoses);
        const float ratio = std::clamp(
            m_fadeElapsedSeconds / (std::max)(m_fadeDurationSeconds, 0.0001f), 0.0f, 1.0f);
        for (std::size_t index = 0; index < m_currentPoses.size(); ++index)
        {
            // 双方でチャンネルが無いボーンは bindLocal をそのまま維持します
            // （分解→再合成が非可逆なため）。
            if (!m_currentPoses[index].m_animated && !m_previousPoses[index].m_animated)
            {
                continue;
            }
            m_currentPoses[index].m_scale = DirectX::SimpleMath::Vector3::Lerp(
                m_previousPoses[index].m_scale, m_currentPoses[index].m_scale, ratio);
            m_currentPoses[index].m_rotation = DirectX::SimpleMath::Quaternion::Slerp(
                m_previousPoses[index].m_rotation, m_currentPoses[index].m_rotation, ratio);
            m_currentPoses[index].m_translation = DirectX::SimpleMath::Vector3::Lerp(
                m_previousPoses[index].m_translation, m_currentPoses[index].m_translation, ratio);
            m_currentPoses[index].m_local = ComposeLocalMatrix(
                m_currentPoses[index].m_scale,
                m_currentPoses[index].m_rotation,
                m_currentPoses[index].m_translation);
        }
        if (ratio >= 1.0f)
        {
            m_previousClip = nullptr;
        }
    }
    ApplyBoneCorrections(m_currentPoses);
    ApplyUpperBodyAimPitch(m_currentPoses);
    BuildPalette(m_currentPoses);
    if (m_crouchWeight > 0.0f) ApplyCrouch();
    m_isPaletteDirty = true;
    StoreCurrentClipPhase();
}

// 初回だけ脚の階層を分類し、別の骨格では呼び出し側の代替表示を使います。
bool SkinnedModelInstance::SetCrouchWeight(float weight)
{
    m_crouchWeight = 0.0f;
    if (!std::isfinite(weight) || weight <= 0.0f) return true;
    if (!m_model || !m_currentClip) return false;
    if (m_crouchBranches.empty())
    {
        const auto& bones = m_model->GetSkeleton();
        for (int side = 0; side < 2; ++side)
        {
            const std::string prefix = side == 0 ? "mixamorig:Left" : "mixamorig:Right";
            auto& leg = m_legs[side];
            leg = {m_model->FindBoneIndex(prefix + "UpLeg"), m_model->FindBoneIndex(prefix + "Leg"),
                m_model->FindBoneIndex(prefix + "Foot")};
            if (leg.hip < 0 || leg.knee < 0 || leg.ankle < 0
                || bones[leg.knee].m_parentIndex != leg.hip || bones[leg.ankle].m_parentIndex != leg.knee)
                return false;
        }
        m_crouchBranches.resize(bones.size());
        for (size_t i = 0; i < bones.size(); ++i)
        {
            const int parent = bones[i].m_parentIndex;
            auto& part = m_crouchBranches[i];
            part = parent < 0 ? 0 : m_crouchBranches[parent];
            for (int side = 0; side < 2; ++side)
            {
                const auto& leg = m_legs[side];
                if (static_cast<int>(i) == leg.hip) part = static_cast<std::uint8_t>(1 + side * 2);
                if (static_cast<int>(i) == leg.knee) part = static_cast<std::uint8_t>(2 + side * 2);
                if (static_cast<int>(i) == leg.ankle) part = 5;
            }
        }
    }
    m_crouchWeight = (std::min)(weight, 1.0f);
    return true;
}

// 脚の長さを保つ二関節IKです。歩行クリップの足先と上半身の照準はそのまま使います。
void SkinnedModelInstance::ApplyCrouch()
{
    using DirectX::SimpleMath::Matrix;
    const Vector3 up{0, 1, 0};
    const Vector3 forward = m_upperBodyAimRightAxis.Cross(up);
    const auto& left = m_legs[0];
    const float length = (m_globalPose[left.hip].Translation() - m_globalPose[left.knee].Translation()).Length()
        + (m_globalPose[left.knee].Translation() - m_globalPose[left.ankle].Translation()).Length();
    // キャラクターの単位系に依存しないよう、脚長に対する割合で腰を下げて後ろへ引きます。
    const Vector3 offset = (-0.62f * up - 0.14f * forward) * (length * m_crouchWeight);
    std::array<Matrix, 5> moves;
    moves[0] = Matrix::CreateTranslation(offset);
    for (int side = 0; side < 2; ++side)
    {
        const auto& leg = m_legs[side];
        const auto hip = m_globalPose[leg.hip].Translation();
        const auto knee = m_globalPose[leg.knee].Translation();
        const auto ankle = m_globalPose[leg.ankle].Translation();
        const auto target = hip + offset;
        const auto upper = knee - hip;
        const auto lower = ankle - knee;
        auto axis = ankle - target;
        const float distance = axis.Length();
        if (distance < 0.0001f || distance > upper.Length() + lower.Length()) return;
        axis /= distance;
        auto bend = forward - axis * forward.Dot(axis);
        if (bend.LengthSquared() < 0.000001f) return;
        bend.Normalize();
        // 移動中は膝が正面を向いているとは限りません。元の曲げ方向から徐々に正面へ回します。
        const auto originalAxis = ankle - hip;
        if (m_crouchWeight < 1.0f && originalAxis.LengthSquared() > 0.000001f)
        {
            auto pole = upper - originalAxis * (upper.Dot(originalAxis) / originalAxis.LengthSquared());
            pole -= axis * pole.Dot(axis);
            if (pole.LengthSquared() > 0.000001f)
            {
                pole.Normalize();
                const auto tangent = axis.Cross(pole);
                const float angle = std::atan2(tangent.Dot(bend), pole.Dot(bend)) * m_crouchWeight;
                bend = pole * std::cos(angle) + tangent * std::sin(angle);
            }
        }
        const float along = (upper.LengthSquared() - lower.LengthSquared() + distance * distance) / (2 * distance);
        const float height = std::sqrt((std::max)(0.0f, upper.LengthSquared() - along * along));
        const auto joint = target + axis * along + bend * height;
        moves[1 + side * 2] = Matrix::CreateTranslation(-hip)
            * RotationMath::RotateBetween(upper, joint - target) * Matrix::CreateTranslation(target);
        moves[2 + side * 2] = Matrix::CreateTranslation(-knee)
            * RotationMath::RotateBetween(lower, ankle - joint) * Matrix::CreateTranslation(joint);
    }
    const auto& bones = m_model->GetSkeleton();
    for (size_t i = 0; i < bones.size(); ++i)
    {
        const auto branch = m_crouchBranches[i];
        if (branch == 5) continue;
        m_globalPose[i] *= moves[branch];
        m_globalPoseBeforeSelfCorrection[i] *= moves[branch];
        m_bonePalette[i] = bones[i].m_offset * m_globalPose[i] * m_model->GetGlobalInverse();
    }
}

// 前腕以下と上腕側を分類し、補正時に対象外のボーンを走査しないようにします。
SkinnedModelInstance::SupportArm SkinnedModelInstance::FindSupportArm() const
{
    SupportArm arm;
    const auto& skeleton = m_model->GetSkeleton();
    arm.shoulder = m_model->FindBoneIndex("mixamorig:LeftArm");
    arm.elbow = m_model->FindBoneIndex("mixamorig:LeftForeArm");
    if (arm.shoulder < 0 || arm.elbow < 0) return {};

    constexpr std::array names{"Middle1", "Index1", "Thumb2", "Index3", "Thumb3"};
    for (size_t i = 0; i < names.size(); ++i)
    {
        arm.palmJoints[i] = m_model->FindBoneIndex(std::string("mixamorig:LeftHand") + names[i]);
        if (arm.palmJoints[i] < 0) return {};
    }
    for (size_t i = 0; i < skeleton.size(); ++i)
    {
        bool belowElbow = false;
        for (int parent = static_cast<int>(i); parent >= 0; parent = skeleton[parent].m_parentIndex)
        {
            if (parent == arm.elbow) belowElbow = true;
            if (parent == arm.shoulder)
            {
                (belowElbow ? arm.lowerBones : arm.upperBones).push_back(i);
                break;
            }
        }
    }
    for (int joint : arm.palmJoints)
    {
        if (std::find(arm.lowerBones.begin(), arm.lowerBones.end(), static_cast<size_t>(joint))
            == arm.lowerBones.end()) return {};
    }
    return arm;
}

// 肩から肘、肘から掌までの長さと元の肘の曲がる側を保ち、指を前腕と一緒に移動します。
void SkinnedModelInstance::PlaceLeftPalm(const Vector3& _target)
{
    using DirectX::SimpleMath::Matrix;
    if (!m_model || m_globalPose.empty()) return;
    if (!m_supportArm) m_supportArm = FindSupportArm();
    const auto& arm = *m_supportArm;
    if (arm.lowerBones.empty()) return;
    const auto shoulder = m_globalPose[arm.shoulder].Translation();
    const auto elbow = m_globalPose[arm.elbow].Translation();
    Vector3 palm{};
    for (int joint : arm.palmJoints) palm += m_globalPose[joint].Translation();
    palm /= static_cast<float>(arm.palmJoints.size());

    const Vector3 upper = elbow - shoulder;
    const Vector3 lower = palm - elbow;
    Vector3 axis = _target - shoulder;
    const float distance = axis.Length();
    const float upperLength = upper.Length();
    const float lowerLength = lower.Length();
    constexpr float epsilon = 1.0e-5f;
    if (!(distance > epsilon && upperLength > epsilon && lowerLength > epsilon)) return;
    axis /= distance;
    Vector3 bend = upper - axis * upper.Dot(axis);
    if (bend.LengthSquared() < epsilon * epsilon)
    {
        bend = axis.Cross(std::abs(axis.y) < 0.9f ? Vector3{0, 1, 0} : Vector3{1, 0, 0});
    }
    bend.Normalize();
    const float reach = std::clamp(distance, (std::max)(epsilon, std::abs(upperLength - lowerLength)),
        upperLength + lowerLength);
    const float along = (upperLength * upperLength - lowerLength * lowerLength + reach * reach) / (2.0f * reach);
    const float height = std::sqrt((std::max)(0.0f, upperLength * upperLength - along * along));
    const Vector3 newElbow = shoulder + axis * along + bend * height;
    const Vector3 end = shoulder + axis * reach;

    const auto& skeleton = m_model->GetSkeleton();
    // モデル空間の剛体変換を枝ごとに一度作り、描画・装備参照・影の姿勢を一致させます。
    const auto moveBranch = [&](const std::vector<size_t>& bones, const Matrix& move)
    {
        for (size_t i : bones)
        {
            m_globalPose[i] *= move;
            m_globalPoseBeforeSelfCorrection[i] *= move;
            m_bonePalette[i] = skeleton[i].m_offset * m_globalPose[i] * m_model->GetGlobalInverse();
        }
    };
    moveBranch(arm.upperBones, Matrix::CreateTranslation(-shoulder)
        * RotationMath::RotateBetween(upper, newElbow - shoulder) * Matrix::CreateTranslation(shoulder));
    moveBranch(arm.lowerBones, Matrix::CreateTranslation(-elbow)
        * RotationMath::RotateBetween(lower, end - newElbow) * Matrix::CreateTranslation(newElbow));
    m_isPaletteDirty = true;
}

// 上半身へ加算する照準Pitchを設定する関数
void SkinnedModelInstance::SetUpperBodyAimPitchDegrees(float _pitchDegrees)
{
    SetUpperBodyAimPitchDegrees(
        _pitchDegrees,
        DirectX::SimpleMath::Vector3{ 1.0f, 0.0f, 0.0f });
}

// 上半身へ加算する照準Pitchとモデル空間右軸を設定する関数
void SkinnedModelInstance::SetUpperBodyAimPitchDegrees(
    float _pitchDegrees,
    const DirectX::SimpleMath::Vector3& _modelSpaceRightAxis)
{
    m_upperBodyAimPitchDegrees = 0.0f;
    if (std::isfinite(_pitchDegrees))
    {
        m_upperBodyAimPitchDegrees = std::clamp(_pitchDegrees, -75.0f, 85.0f);
    }
    const float axisLengthSquared = _modelSpaceRightAxis.LengthSquared();
    if (std::isfinite(_modelSpaceRightAxis.x)
        && std::isfinite(_modelSpaceRightAxis.y)
        && std::isfinite(_modelSpaceRightAxis.z)
        && std::isfinite(axisLengthSquared)
        && axisLengthSquared > 0.000001f)
    {
        m_upperBodyAimRightAxis = _modelSpaceRightAxis / std::sqrt(axisLengthSquared);
    }
    else
    {
        m_upperBodyAimRightAxis = DirectX::SimpleMath::Vector3{ 1.0f, 0.0f, 0.0f };
    }
}

// 再生速度倍率を設定する関数
void SkinnedModelInstance::SetPlaybackSpeed(float _playbackSpeed)
{
    m_playbackSpeed = 1.0f;
    if (std::isfinite(_playbackSpeed))
    {
        m_playbackSpeed = (std::max)(_playbackSpeed, 0.0f);
    }
}

// 再生速度倍率を取得する関数
float SkinnedModelInstance::GetPlaybackSpeed() const
{
    return m_playbackSpeed;
}

// 現在クリップの再生時刻を設定する関数
void SkinnedModelInstance::SetTime(double _timeSeconds)
{
    if (m_currentClip == nullptr)
    {
        return;
    }
    m_previousClip = nullptr;
    m_fadeDurationSeconds = 0.0f;
    m_fadeElapsedSeconds = 0.0f;
    m_currentTimeSeconds = 0.0;
    if (std::isfinite(_timeSeconds))
    {
        m_currentTimeSeconds = (std::max)(_timeSeconds, 0.0);
    }
    Update(0.0f);
}

// 現在クリップの再生時刻を取得する関数
double SkinnedModelInstance::GetTimeSeconds() const
{
    if (m_currentClip == nullptr)
    {
        return 0.0;
    }
    return NormalizeTime(*m_currentClip, m_currentTimeSeconds, m_currentLoop);
}

// 現在クリップの長さを取得する関数
double SkinnedModelInstance::GetDurationSeconds() const
{
    if (m_currentClip == nullptr)
    {
        return 0.0;
    }
    return m_currentClip->m_durationSeconds;
}

// 現在パレットをper-instance定数バッファへ書いてb3へ設定する関数
bool SkinnedModelInstance::BindBoneBuffer() const
{
    if (!m_model || m_bonePalette.empty() || GetDevice() == nullptr || GetContext() == nullptr)
    {
        return false;
    }
    if (m_boneBuffer == nullptr)
    {
        D3D11_BUFFER_DESC description{};
        description.ByteWidth = static_cast<UINT>(sizeof(DirectX::XMFLOAT4X4) * ModelSkinning::BONE_MAX);
        description.Usage = D3D11_USAGE_DYNAMIC;
        description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(GetDevice()->CreateBuffer(&description, nullptr, &m_boneBuffer)))
        {
            Logger::Error("[SkinnedModelInstance] Failed to create the bone constant buffer.");
            return false;
        }
    }
    if (m_isPaletteDirty)
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(GetContext()->Map(m_boneBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            return false;
        }
        auto* destination = static_cast<DirectX::XMFLOAT4X4*>(mapped.pData);
        for (std::size_t index = 0; index < ModelSkinning::BONE_MAX; ++index)
        {
            DirectX::SimpleMath::Matrix matrix;
            // 定数バッファの未使用ボーンには、変形しない単位行列を送ります。
            if (index < m_bonePalette.size())
            {
                matrix = m_bonePalette[index];
            }
            else
            {
                matrix = MakeIdentityMatrix();
            }
            DirectX::XMStoreFloat4x4(&destination[index], matrix.Transpose());
        }
        GetContext()->Unmap(m_boneBuffer, 0);
        m_isPaletteDirty = false;
    }
    GetContext()->VSSetConstantBuffers(3, 1, &m_boneBuffer);
    return true;
}

// 現在クリップ名を取得する関数
const std::string& SkinnedModelInstance::GetCurrentClipName() const
{
    return m_currentClipName;
}

// 非ループクリップが終端へ達したか確認する関数
bool SkinnedModelInstance::IsFinished() const
{
    return m_currentClip != nullptr && !m_currentLoop
        && m_currentTimeSeconds >= m_currentClip->m_durationSeconds;
}

// CPU側ボーンパレットを取得する関数
const std::vector<DirectX::SimpleMath::Matrix>& SkinnedModelInstance::GetBonePalette() const
{
    return m_bonePalette;
}

// 現在のグローバルボーン姿勢を取得する関数
const std::vector<DirectX::SimpleMath::Matrix>& SkinnedModelInstance::GetGlobalPose() const
{
    return m_globalPose;
}

// ボーン名と補正値の対応表を名前解決して設定する関数
void SkinnedModelInstance::SetBoneCorrections(
    const std::unordered_map<std::string, BoneCorrection>& _corrections)
{
    std::fill(m_hasBoneCorrection.begin(), m_hasBoneCorrection.end(), false);
    if (!m_model)
    {
        return;
    }

    const auto& skeleton = m_model->GetSkeleton();
    for (const auto& [boneName, correction] : _corrections)
    {
        const int boneIndex = m_model->FindBoneIndex(boneName);
        if (boneIndex < 0
            || static_cast<std::size_t>(boneIndex) >= skeleton.size()
            || !skeleton[static_cast<std::size_t>(boneIndex)].m_hasVertexWeight
            || !std::isfinite(correction.m_positionOffset.x)
            || !std::isfinite(correction.m_positionOffset.y)
            || !std::isfinite(correction.m_positionOffset.z)
            || !std::isfinite(correction.m_rotationEulerDegrees.x)
            || !std::isfinite(correction.m_rotationEulerDegrees.y)
            || !std::isfinite(correction.m_rotationEulerDegrees.z))
        {
            continue;
        }
        const std::size_t index = static_cast<std::size_t>(boneIndex);
        m_boneCorrections[index] = correction;
        m_hasBoneCorrection[index] = true;
    }
    m_isPaletteDirty = true;
}

// 指定ボーンへ補正値を設定する関数
void SkinnedModelInstance::SetBoneCorrection(
    const std::string& _boneName,
    const BoneCorrection& _correction)
{
    if (!m_model)
    {
        return;
    }
    const int boneIndex = m_model->FindBoneIndex(_boneName);
    const auto& skeleton = m_model->GetSkeleton();
    if (boneIndex < 0
        || static_cast<std::size_t>(boneIndex) >= skeleton.size()
        || !skeleton[static_cast<std::size_t>(boneIndex)].m_hasVertexWeight
        || !std::isfinite(_correction.m_positionOffset.x)
        || !std::isfinite(_correction.m_positionOffset.y)
        || !std::isfinite(_correction.m_positionOffset.z)
        || !std::isfinite(_correction.m_rotationEulerDegrees.x)
        || !std::isfinite(_correction.m_rotationEulerDegrees.y)
        || !std::isfinite(_correction.m_rotationEulerDegrees.z))
    {
        return;
    }
    const std::size_t index = static_cast<std::size_t>(boneIndex);
    m_boneCorrections[index] = _correction;
    m_hasBoneCorrection[index] = true;
    m_isPaletteDirty = true;
    Update(0.0f);
}

// 指定ボーンの補正値を解除する関数
void SkinnedModelInstance::ClearBoneCorrection(const std::string& _boneName)
{
    if (!m_model)
    {
        return;
    }
    const int boneIndex = m_model->FindBoneIndex(_boneName);
    if (boneIndex < 0 || static_cast<std::size_t>(boneIndex) >= m_hasBoneCorrection.size())
    {
        return;
    }
    m_hasBoneCorrection[static_cast<std::size_t>(boneIndex)] = false;
    m_boneCorrections[static_cast<std::size_t>(boneIndex)] = BoneCorrection{};
    m_isPaletteDirty = true;
    Update(0.0f);
}

// 指定ボーンへ設定中の補正値を取得する関数
BoneCorrection SkinnedModelInstance::GetBoneCorrection(std::size_t _boneIndex) const
{
    if (_boneIndex >= m_boneCorrections.size()
        || _boneIndex >= m_hasBoneCorrection.size()
        || !m_hasBoneCorrection[_boneIndex])
    {
        return {};
    }
    return m_boneCorrections[_boneIndex];
}

// 選択ボーン自身の補正前グローバル姿勢を取得する関数
const std::vector<DirectX::SimpleMath::Matrix>&
SkinnedModelInstance::GetGlobalPoseBeforeSelfCorrection() const
{
    return m_globalPoseBeforeSelfCorrection;
}

// ローカル姿勢へ位置・回転補正を左から合成する関数
DirectX::SimpleMath::Matrix SkinnedModelInstance::ApplyBoneCorrection(
    const DirectX::SimpleMath::Matrix& _poseLocal,
    const BoneCorrection& _correction)
{
    const float degreesToRadians = DirectX::XM_PI / 180.0f;
    const DirectX::SimpleMath::Matrix correctionMatrix =
        DirectX::SimpleMath::Matrix::CreateFromYawPitchRoll(
            _correction.m_rotationEulerDegrees.y * degreesToRadians,
            _correction.m_rotationEulerDegrees.x * degreesToRadians,
            _correction.m_rotationEulerDegrees.z * degreesToRadians)
        * DirectX::SimpleMath::Matrix::CreateTranslation(
            _correction.m_positionOffset);
    return correctionMatrix * _poseLocal;
}

// 記録済みのループ位相を取得する関数
double SkinnedModelInstance::FindClipPhaseSeconds(const std::string& _name) const
{
    const auto found = m_clipPhaseSeconds.find(_name);
    if (found == m_clipPhaseSeconds.end())
    {
        return 0.0;
    }
    return found->second;
}

// 現在クリップのループ位相を記録する関数
void SkinnedModelInstance::StoreCurrentClipPhase()
{
    if (m_currentClip == nullptr || m_currentClipName.empty())
    {
        return;
    }
    m_clipPhaseSeconds[m_currentClipName] =
        NormalizeTime(*m_currentClip, m_currentTimeSeconds, m_currentLoop);
}

// 再生時刻をループまたは終端へ補正する関数
double SkinnedModelInstance::NormalizeTime(
    const Model::AnimationClip& _clip, double _timeSeconds, bool _loop)
{
    return ModelSkinning::NormalizeClipTime(_clip.m_durationSeconds, _timeSeconds, _loop);
}

// 指定クリップのローカル姿勢を評価する関数
void SkinnedModelInstance::EvaluatePose(
    const Model::AnimationClip& _clip,
    double _timeSeconds,
    std::vector<LocalPose>& _poses) const
{
    const std::vector<Model::SkeletonBone>& skeleton = m_model->GetSkeleton();
    _poses.resize(skeleton.size());
    for (std::size_t index = 0; index < skeleton.size(); ++index)
    {
        LocalPose& pose = _poses[index];
        const Model::AnimationChannel& channel = _clip.m_channels[index];
        const bool animated = !channel.m_positions.empty()
            || !channel.m_rotations.empty()
            || !channel.m_scales.empty();
        pose.m_animated = animated;

        // bindLocal の分解は失敗し得る（assimpの$AssimpFbx$ピボットや左手変換で
        // 行列式が負になる）。戻り値を確認せず使うと scale が 0 になり手足が
        // つぶれるため、既定値で初期化してから best-effort で分解する。
        DirectX::SimpleMath::Vector3 bindScale{ 1.0f, 1.0f, 1.0f };
        DirectX::SimpleMath::Quaternion bindRotation{ 0.0f, 0.0f, 0.0f, 1.0f };
        DirectX::SimpleMath::Vector3 bindTranslation{ 0.0f, 0.0f, 0.0f };
        DirectX::SimpleMath::Matrix bindLocal = skeleton[index].m_bindLocal;
        bindLocal.Decompose(bindScale, bindRotation, bindTranslation);

        if (animated)
        {
            pose.m_translation = SampleVector(channel.m_positions, _timeSeconds, bindTranslation);
            pose.m_rotation = SampleRotation(channel.m_rotations, _timeSeconds, bindRotation);
            pose.m_scale = SampleVector(channel.m_scales, _timeSeconds, bindScale);
            pose.m_local = ComposeLocalMatrix(pose.m_scale, pose.m_rotation, pose.m_translation);
        }
        else
        {
            // チャンネルの無いノード（$AssimpFbx$ ピボット・アーマチュア等）は
            // 分解→再合成が非可逆なので bindLocal をそのまま採用する。
            // SRT はクロスフェード時のブレンド元としてのみ使う。
            pose.m_scale = bindScale;
            pose.m_rotation = bindRotation;
            pose.m_translation = bindTranslation;
            pose.m_local = skeleton[index].m_bindLocal;
        }
        pose.m_uncorrectedLocal = pose.m_local;
    }
}

// クロスフェード後のローカル姿勢へ登録済み補正を適用する関数
void SkinnedModelInstance::ApplyBoneCorrections(std::vector<LocalPose>& _poses) const
{
    for (std::size_t index = 0; index < _poses.size(); ++index)
    {
        _poses[index].m_uncorrectedLocal = _poses[index].m_local;
        if (index < m_hasBoneCorrection.size() && m_hasBoneCorrection[index])
        {
            _poses[index].m_local = ApplyBoneCorrection(
                _poses[index].m_local,
                m_boneCorrections[index]);
        }
    }
}

// クリップ固有の再生速度を安全な範囲へ補正する関数
float SkinnedModelInstance::NormalizeClipSpeed(float _clipSpeed)
{
    if (std::isfinite(_clipSpeed))
    {
        return (std::max)(_clipSpeed, 0.0f);
    }
    return 1.0f;
}

// 保存済み補正後の上半身へモデル空間の照準Pitchを分配する関数
void SkinnedModelInstance::ApplyUpperBodyAimPitch(std::vector<LocalPose>& _poses)
{
    if (m_upperBodyAimPitchDegrees == 0.0f || !m_model)
    {
        return;
    }

    const std::vector<Model::SkeletonBone>& skeleton = m_model->GetSkeleton();
    m_globalMatrices.resize(skeleton.size());
    const float degreesToRadians = DirectX::XM_PI / 180.0f;
    for (std::size_t index = 0; index < skeleton.size(); ++index)
    {
        DirectX::SimpleMath::Matrix parentGlobal;
        DirectX::SimpleMath::Matrix global;
        // ルートボーンには親が無いため、ローカル姿勢をそのまま使います。
        if (skeleton[index].m_parentIndex >= 0)
        {
            parentGlobal = m_globalMatrices[static_cast<std::size_t>(skeleton[index].m_parentIndex)];
            global = _poses[index].m_local * parentGlobal;
        }
        else
        {
            parentGlobal = MakeIdentityMatrix();
            global = _poses[index].m_local;
        }
        const float weight = GetUpperBodyAimWeight(skeleton[index].m_name);
        if (weight > 0.0f)
        {
            // DirectXの正回転は右軸周りで表示前方を下へ向けるため、照準の正値（上向き）とは逆符号です。
            const DirectX::SimpleMath::Matrix pitch =
                DirectX::SimpleMath::Matrix::CreateFromAxisAngle(
                    m_upperBodyAimRightAxis,
                    -m_upperBodyAimPitchDegrees * weight * degreesToRadians);
            const DirectX::SimpleMath::Vector3 pivot = global.Translation();
            const DirectX::SimpleMath::Matrix aroundPivot =
                DirectX::SimpleMath::Matrix::CreateTranslation(-pivot)
                * pitch
                * DirectX::SimpleMath::Matrix::CreateTranslation(pivot);
            // モデル空間Pitchを親ローカル空間へ変換することで、各ボーンのローカル軸に依存しません。
            _poses[index].m_local = global * aroundPivot * parentGlobal.Invert();
            if (skeleton[index].m_parentIndex >= 0)
            {
                global = _poses[index].m_local * parentGlobal;
            }
            else
            {
                global = _poses[index].m_local;
            }
        }
        m_globalMatrices[index] = global;
    }
}

// ローカル姿勢から階層行列とボーンパレットを作る関数
void SkinnedModelInstance::BuildPalette(const std::vector<LocalPose>& _poses)
{
    const std::vector<Model::SkeletonBone>& skeleton = m_model->GetSkeleton();
    m_globalMatrices.resize(skeleton.size());
    m_bonePalette.resize(skeleton.size());
    m_globalPose.resize(skeleton.size());
    m_globalPoseBeforeSelfCorrection.resize(skeleton.size());
    for (std::size_t index = 0; index < skeleton.size(); ++index)
    {
        const DirectX::SimpleMath::Matrix& local = _poses[index].m_local;
        DirectX::SimpleMath::Matrix parentGlobal;
        if (skeleton[index].m_parentIndex >= 0)
        {
            parentGlobal = m_globalMatrices[static_cast<std::size_t>(skeleton[index].m_parentIndex)];
            m_globalMatrices[index] = local * parentGlobal;
        }
        else
        {
            parentGlobal = MakeIdentityMatrix();
            m_globalMatrices[index] = local;
        }
        m_globalPose[index] = m_globalMatrices[index];
        m_globalPoseBeforeSelfCorrection[index] = _poses[index].m_uncorrectedLocal
            * parentGlobal;
        m_bonePalette[index] = skeleton[index].m_offset
            * m_globalMatrices[index]
            * m_model->GetGlobalInverse();
    }
}
