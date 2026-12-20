#pragma once

#include <memory>
#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "10-Resource/BoneCorrectionStore.h"
#include "Model.h"

struct ID3D11Buffer;

/** @brief 共有Modelに対する1体分のアニメーション状態とボーンパレットです。 */
class SkinnedModelInstance
{
public:
    /** @brief スキンインスタンスを生成します。 @param[in] _model 共有する不変Modelです。 */
    explicit SkinnedModelInstance(std::shared_ptr<const Model> _model);
    /** @brief per-instance定数バッファを破棄します。 */
    ~SkinnedModelInstance();

    SkinnedModelInstance(const SkinnedModelInstance&) = delete;
    SkinnedModelInstance& operator=(const SkinnedModelInstance&) = delete;

    /** @brief 指定開始時刻からクリップを即時再生します。 @param[in] _name クリップ名です。 @param[in] _loop ループする場合はtrueです。 @param[in] _startTimeSeconds 開始時刻です。 @param[in] _clipSpeed クリップ固有の速度倍率です。 @return 再生できた場合はtrueです。 */
    bool PlayClip(const std::string& _name, bool _loop, double _startTimeSeconds = 0.0, float _clipSpeed = 1.0f);
    /** @brief 指定秒でクリップをクロスフェードします。 @param[in] _name 遷移先です。 @param[in] _loop ループする場合はtrueです。 @param[in] _seconds 遷移秒数です。 @param[in] _startTimeSeconds 遷移先の開始時刻です。 @param[in] _clipSpeed 遷移先クリップ固有の速度倍率です。 @return 遷移を開始した場合はtrueです。 */
    bool CrossFadeTo(const std::string& _name, bool _loop, float _seconds, double _startTimeSeconds = 0.0, float _clipSpeed = 1.0f);
    /** @brief 再生時刻とボーン姿勢を進めます。 @param[in] _deltaTime 経過秒数です。 */
    void Update(float _deltaTime);
    /** @brief 専用クリップがないときの脚の屈伸を指定します。@return 両脚の関節を利用できる場合はtrueです。 */
    bool SetCrouching(bool _isCrouching) { return SetCrouchWeight(_isCrouching ? 1.0f : 0.0f); }
    /** @brief 腰を下げる割合を指定します。0は元の姿勢、1は完全なしゃがみです。 */
    bool SetCrouchWeight(float weight);
    /** @brief 評価済みの左腕を二関節IKで装備へ合わせます。 @param[in] _target モデル空間の掌の接点です。 */
    void PlaceLeftPalm(const Vector3& _target);
    /** @brief 上半身へ加算する照準Pitchを標準右軸で設定します。@param[in] _pitchDegrees 正値を上向きとする角度です。有限値は-75度から85度へ制限し、非有限値は0度として扱います。 */
    void SetUpperBodyAimPitchDegrees(float _pitchDegrees);
    /** @brief 上半身へ加算する照準Pitchとモデル空間右軸を設定します。@param[in] _pitchDegrees 正値を上向きとする角度です。@param[in] _modelSpaceRightAxis 表示上のキャラクター右向きを表す正規化可能なモデル空間軸です。 */
    void SetUpperBodyAimPitchDegrees(
        float _pitchDegrees,
        const DirectX::SimpleMath::Vector3& _modelSpaceRightAxis);
    /** @brief 再生速度倍率を設定します。 @param[in] _playbackSpeed 0以上の速度倍率です。 */
    void SetPlaybackSpeed(float _playbackSpeed);
    /** @brief 再生速度倍率を取得します。 @return 現在の速度倍率です。 */
    float GetPlaybackSpeed() const;
    /** @brief 現在クリップの再生時刻を設定します。 @param[in] _timeSeconds 設定する秒数です。 */
    void SetTime(double _timeSeconds);
    /** @brief 現在クリップの再生時刻を取得します。 @return 正規化済みの秒数です。 */
    double GetTimeSeconds() const;
    /** @brief 現在クリップの長さを取得します。 @return クリップ長です。未再生なら0です。 */
    double GetDurationSeconds() const;
    /** @brief 現在のパレットをGPUのb3へ設定します。 @return 設定できた場合はtrueです。 */
    bool BindBoneBuffer() const;
    /** @brief 現在クリップ名を取得します。 @return 未再生なら空文字列です。 */
    const std::string& GetCurrentClipName() const;
    /** @brief 非ループクリップが終端へ達したか確認します。 @return 終了済みならtrueです。 */
    bool IsFinished() const;
    /** @brief CPU側ボーンパレットを取得します。 @return ボーン番号順の行列です。 */
    const std::vector<DirectX::SimpleMath::Matrix>& GetBonePalette() const;
    /** @brief 現在のグローバルボーン姿勢を取得します。 @return ボーン番号順の行列です。 */
    const std::vector<DirectX::SimpleMath::Matrix>& GetGlobalPose() const;
    /** @brief 頂点ウェイトを持つボーンへ補正値を名前解決して設定します。 @param[in] _corrections ボーン名と補正値の対応表です。 */
    void SetBoneCorrections(
        const std::unordered_map<std::string, BoneCorrection>& _corrections);
    /** @brief 指定ボーンへ補正値を設定します。 @param[in] _boneName ボーン名です。 @param[in] _correction 設定する補正値です。 */
    void SetBoneCorrection(
        const std::string& _boneName,
        const BoneCorrection& _correction);
    /** @brief 指定ボーンの補正値を解除します。 @param[in] _boneName ボーン名です。 */
    void ClearBoneCorrection(const std::string& _boneName);
    /** @brief 指定ボーンへ設定中の補正値を取得します。 @param[in] _boneIndex ボーン添字です。 @return 設定中の補正値、未設定時は既定値です。 */
    BoneCorrection GetBoneCorrection(std::size_t _boneIndex) const;
    /** @brief 選択ボーン自身の補正前グローバル姿勢を取得します。 @return 自身の補正だけを除いたボーン番号順の行列です。 */
    const std::vector<DirectX::SimpleMath::Matrix>& GetGlobalPoseBeforeSelfCorrection() const;
    /** @brief ローカル姿勢へ位置・回転補正を左から合成します。 @param[in] _poseLocal 補正前のローカル姿勢です。 @param[in] _correction 適用する補正です。 @return 補正後のローカル姿勢です。 */
    static DirectX::SimpleMath::Matrix ApplyBoneCorrection(
        const DirectX::SimpleMath::Matrix& _poseLocal,
        const BoneCorrection& _correction);

private:
    /** @brief 1ボーンの補間可能なローカル姿勢です。 */
    struct LocalPose
    {
        DirectX::SimpleMath::Vector3 m_scale{ 1.0f, 1.0f, 1.0f };
        DirectX::SimpleMath::Quaternion m_rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
        DirectX::SimpleMath::Vector3 m_translation{ 0.0f, 0.0f, 0.0f };
        //!< サンプリング済み、または bindLocal をそのまま採用したローカル行列です。
        DirectX::SimpleMath::Matrix m_local{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        //!< 自身の補正を適用する前のローカル行列です。
        DirectX::SimpleMath::Matrix m_uncorrectedLocal{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        //!< このボーンにアニメチャンネルのキーがあるかどうかです。
        bool m_animated = false;
    };

    /** @brief 再生時刻をループまたは終端へ補正します。 @param[in] _clip 対象クリップです。 @param[in] _timeSeconds 元時刻です。 @param[in] _loop ループする場合はtrueです。 @return 補正後の時刻です。 */
    static double NormalizeTime(const Model::AnimationClip& _clip, double _timeSeconds, bool _loop);
    /** @brief クリップ固有の再生速度を安全な範囲へ補正します。 @param[in] _clipSpeed 元の速度倍率です。 @return 補正後の速度倍率です。 */
    static float NormalizeClipSpeed(float _clipSpeed);
    /** @brief 指定クリップのローカル姿勢を評価します。 @param[in] _clip 対象クリップです。 @param[in] _timeSeconds 再生時刻です。 @param[out] _poses 評価結果です。 */
    void EvaluatePose(const Model::AnimationClip& _clip, double _timeSeconds, std::vector<LocalPose>& _poses) const;
    /** @brief クロスフェード後のローカル姿勢へ登録済み補正を適用します。 @param[in,out] _poses 補正対象の姿勢列です。 */
    void ApplyBoneCorrections(std::vector<LocalPose>& _poses) const;
    /** @brief 保存済み補正後の上半身へモデル空間の照準Pitchを分配します。@param[in,out] _poses 補正済みのローカル姿勢列です。 */
    void ApplyUpperBodyAimPitch(std::vector<LocalPose>& _poses);
    /** @brief ローカル姿勢から階層行列とパレットを作ります。 @param[in] _poses ボーン番号順の姿勢です。 */
    void BuildPalette(const std::vector<LocalPose>& _poses);
    /** @brief 記録済みのループ位相を取得します。 @param[in] _name クリップ名です。 @return 記録が無ければ0です。 */
    double FindClipPhaseSeconds(const std::string& _name) const;
    /** @brief 現在クリップのループ位相を記録します。 */
    void StoreCurrentClipPhase();

private:
    std::shared_ptr<const Model> m_model;
    struct Leg
    {
        int hip = -1, knee = -1, ankle = -1;
    };
    /** @brief 姿勢を評価した後、左右の足首を残して膝を前方へ曲げます。 */
    void ApplyCrouch();
    std::array<Leg, 2> m_legs{};
    std::vector<std::uint8_t> m_crouchBranches; //!< 上半身、左右の太腿・すね、足先の分類です。
    float m_crouchWeight = 0.0f;
    struct SupportArm
    {
        int shoulder = -1;
        int elbow = -1;
        std::array<int, 5> palmJoints{};
        std::vector<size_t> upperBones;
        std::vector<size_t> lowerBones;
    };
    /** @brief 左上腕・前腕と指の階層を初回だけ解決します。 @return 利用できるボーンの組です。 */
    SupportArm FindSupportArm() const;
    std::optional<SupportArm> m_supportArm;
    const Model::AnimationClip* m_currentClip = nullptr;
    const Model::AnimationClip* m_previousClip = nullptr;
    std::string m_currentClipName;
    double m_currentTimeSeconds = 0.0;
    double m_previousTimeSeconds = 0.0;
    bool m_currentLoop = true;
    bool m_previousLoop = true;
    float m_currentClipSpeed = 1.0f;
    float m_previousClipSpeed = 1.0f;
    float m_fadeDurationSeconds = 0.0f;
    float m_fadeElapsedSeconds = 0.0f;
    float m_playbackSpeed = 1.0f;
    float m_upperBodyAimPitchDegrees = 0.0f; //!< 保存対象ではないインスタンス固有の照準Pitchです。
    DirectX::SimpleMath::Vector3 m_upperBodyAimRightAxis{ 1.0f, 0.0f, 0.0f }; //!< 表示上の右向きを表すモデル空間軸です。
    std::vector<DirectX::SimpleMath::Matrix> m_bonePalette;
    std::vector<DirectX::SimpleMath::Matrix> m_globalPose;
    std::vector<DirectX::SimpleMath::Matrix> m_globalPoseBeforeSelfCorrection;
    std::vector<LocalPose> m_currentPoses; //!< 現在クリップ評価用の再利用作業配列です。
    std::vector<LocalPose> m_previousPoses; //!< クロスフェード元評価用の再利用作業配列です。
    std::vector<DirectX::SimpleMath::Matrix> m_globalMatrices; //!< 階層計算用の再利用作業配列です。
    //!< クリップ名ごとの最後に再生していた正規化済み時刻です。復帰時の位相引き継ぎに使います。
    std::unordered_map<std::string, double> m_clipPhaseSeconds;
    std::vector<BoneCorrection> m_boneCorrections;
    std::vector<bool> m_hasBoneCorrection;
    mutable ID3D11Buffer* m_boneBuffer = nullptr;
    mutable bool m_isPaletteDirty = true;
};
