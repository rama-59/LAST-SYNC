#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "01-Core/ObjectId.h"
#include "10-Resource/AnimationSourceStore.h"
#include "10-Resource/BoneCorrectionStore.h"
#include "10-Resource/ClipAttachmentStore.h"
#include "10-Resource/EditorModelHistoryStore.h"
#include "HKClientRuntime/Presentation/Player/Animation/PlayerAnimationResolver.h"
#include "EditorGizmo.h"
#include "EditorGizmoMath.h"
#include "AnimationEditorLayout.h"
#include "EditorLocalOffsetGizmo.h"
#include "13-Render/Core/ModelPresentation.h"

class ClientRuntime;
class GameObject;
class Model;
class ModelRendererComponent;
class SkinnedModelInstance;

/** @brief HKGame専用のスキンモデルアニメーションプレビューを管理します。 */
class AnimationEditorSystem final
{
public:
    /** @brief アニメーションエディターを生成します。 @param[in,out] _runtime 表示対象のClientRuntimeです。 @param[in] _modelPath 初期モデルパスです。 */
    AnimationEditorSystem(ClientRuntime& _runtime, std::string _modelPath);
    /** @brief プレビュー用GameObjectを生成してモデルを読み込みます。 @return 初期モデルを読み込めた場合はtrueです。 */
    bool Initialize();
    /** @brief アニメーションエディターのUIとプレビュー補助線を描画します。 */
    void RenderGui();
    /** @brief メインメニューバーの実際の下端を設定します。 @param[in] _menuBottom ImGui座標系のメニューバー下端です。 */
    void SetMainMenuBottom(float _menuBottom);
    /** @brief アニメーション一覧とクリップ導入操作を専用ウィンドウへ描画します。 */
    void RenderAnimationList();
    /** @brief プレビューと地面グリッドの表示を切り替えます。 @param[in] _isVisible 表示する場合はtrueです。 */
    void SetVisible(bool _isVisible);
    /** @brief プレビュー用GameObjectを破棄します。 */
    void Shutdown();

private:
    /** @brief プレビューでクリップを決める駆動モードです。 */
    enum class PREVIEW_DRIVE_MODE : std::uint8_t
    {
        MANUAL,     //!< Play、Stop、BlendなどのUI操作でクリップを決めます。
        LOCOMOTION, //!< WASD入力でクリップを決めます。
    };

    /** @brief 現在ギズモで編集する対象です。 */
    enum class GIZMO_TARGET : std::uint8_t
    {
        WEAPON,
        BONE,
    };

    /** @brief プレビューの描画・スキン参照をまとめた一時コンテキストです。 */
    struct PreviewContext
    {
        GameObject* m_object = nullptr;
        ModelRendererComponent* m_renderer = nullptr;
        Model* m_modelData = nullptr;
        SkinnedModelInstance* m_skin = nullptr;
    };

    /** @brief プレビューGameObjectを検索します。 @return 有効なプレビューオブジェクト、なければnullptrです。 */
    GameObject* GetPreviewObject();
    /** @brief 現在のプレビューで利用できる描画・スキン参照を取得します。 @return 未初期化の参照はnullptrのまま返します。 */
    PreviewContext GetPreviewContext();
    /** @brief モデルのクリップ構成が変化した場合だけ、表示用クリップ一覧を更新します。 @param[in] _model 一覧の元になるモデルです。 */
    void RefreshClipCatalog(const Model& _model);
    /** @brief 現在モデルのキャッシュ済みクリップ一覧を取得します。 @param[in] _model 一覧の元になるモデルです。 @return プレイヤー既定値とモデル登録値を統合した一覧です。 */
    const std::vector<std::string>& GetClipCatalog(const Model& _model);
    /** @brief 入力パスのモデルをプレビューへ読み込みます。 @return 成功時はtrueです。 */
    bool LoadPreviewModel();
    /** @brief 指定モデルへの切り替えを未保存確認後に予約します。 @param[in] _modelPath 切り替え先のモデルパスです。 */
    void RequestModelSwitch(const std::string& _modelPath);
    /** @brief 予約済みモデルの切り替えを保存または破棄後に確定します。 @param[in] _isSavingChanges 保存してから切り替える場合はtrueです。 @return 切り替えに成功した場合はtrueです。 */
    bool ConfirmModelSwitch(bool _isSavingChanges);
    /** @brief 予約済みモデルの切り替えを取り消します。 */
    void CancelModelSwitch();
    /** @brief 予約済みモデルへの切り替え確認モーダルを描画します。 */
    void DrawModelSwitchModal();
    /** @brief 指定モデルをプレビューへ切り替え、履歴とゲーム用モデル設定を保存します。 @param[in] _modelPath 切り替え先のモデルパスです。 @return 切り替えに成功した場合はtrueです。 */
    bool SwitchModel(const std::string& _modelPath);
    /** @brief 保存済みモデルの選択、削除、パス入力を描画します。 */
    void DrawModelSelector();
    /** @brief 現在のモデルを履歴へ登録し、ゲーム用モデル設定を保存します。 @return 履歴またはゲーム用モデル設定を保存できなかった場合はfalseです。 */
    bool SaveCurrentModelSelection();
    /** @brief WASD移動、速度テスト、アニメーション時刻を更新します。 */
    void UpdatePreview();
    /** @brief 手動再生、停止、スクラブ、クロスフェードの操作を描画します。 @param[in,out] _renderer 操作対象のモデル描画Componentです。 @param[in] _model クリップを保持するモデルです。 @param[in,out] _skin 再生状態を保持するスキンです。 */
    void DrawPlaybackPanel(ModelRendererComponent& _renderer, Model& _model, SkinnedModelInstance& _skin);
    /** @brief WASD駆動のプレビュー入力と現在の再生状態を描画します。 @param[in,out] _renderer 操作対象のモデル描画Componentです。 @param[in] _skin 再生状態を表示するスキンです。 */
    void DrawPreviewInputPanel(ModelRendererComponent& _renderer, const SkinnedModelInstance& _skin);
    /** @brief モデルの位置、ヨー、スケールの表示設定を描画します。 @param[in,out] _renderer 変更した表示設定の適用先です。 */
    void DrawPresentationPanel(ModelRendererComponent& _renderer);
    /** @brief 移動再生を停止し、クリップ固有倍率と再生時刻を既定へ戻します。 @param[in,out] _renderer 停止するモデルです。 */
    void StopPreviewPlayback(ModelRendererComponent& _renderer);
    /** @brief 地面、身長リファレンス、スケルトン線を描画します。 */
    void DrawPreviewHelpers() const;
    /** @brief クリップ選択コンボを描画します。 @param[in] _label 表示ラベルです。 @param[in] _id ImGuiの安定したASCII IDです。 @param[in,out] _index 選択添字です。 @return 選択が変化した場合はtrueです。 */
    bool DrawClipCombo(const char* _label, const char* _id, int& _index);
    /** @brief カタログにあるクリップの読み込み状態と追加操作を描画します。 @param[in,out] _renderer プレビューのモデル描画Componentです。 @param[in] _model プレビュー中のモデルです。 */
    void DrawClipCatalog(ModelRendererComponent& _renderer, Model& _model);
    /** @brief クリップごとのアニメーションソース指定を描画します。 @param[in,out] _renderer プレビューのモデル描画Componentです。 @param[in] _model クリップを保持するModelです。 */
    void DrawAnimationSourceCatalog(ModelRendererComponent& _renderer, Model& _model);
    /** @brief 編集中のクリップ別武器表示設定をストアへ保存します。 @return 保存に成功した場合はtrueです。 */
    bool SaveClipAttachments();
    /** @brief 編集した武器姿勢を現在のクリップ設定へ取り込みます。 @param[in] _renderer 編集対象です。 @param[in] _createClipOverride 設定がない場合にクリップ専用姿勢を作成するならtrueです。 @return 画面上の姿勢を安全に取り込めた場合はtrueです。 */
    bool CaptureWeaponPose(ModelRendererComponent& _renderer, bool _createClipOverride = false);
    /** @brief 保存系統ごとの編集状態を比較用文字列にします。 @return 表示、既定姿勢、クリップ、ソースの状態です。 */
    std::array<std::string, 4> GetEditState() const;
    /** @brief すべての保存対象に未保存の変更があるか調べます。 @return 未保存の場合はtrueです。 */
    bool HasUnsavedChanges() const;
    /** @brief 表示・既定姿勢・クリップ設定・登録を一括保存します。 @param[in,out] _renderer 保存対象です。 */
    void SaveAll(ModelRendererComponent& _renderer);
    /** @brief 保存済みのクリップ別武器表示設定を再読み込みします。 */
    void LoadClipAttachments();
    /** @brief 編集中のアニメーションソース指定を保存します。 */
    void SaveAnimationSources();
    /** @brief 保存済みのアニメーションソース指定を読み込みます。 */
    void LoadAnimationSources();
    /** @brief クリップ名に対応する編集中のアニメーションソース指定を検索します。 @param[in] _clipName 検索するクリップ名です。 @return 見つかった設定、未登録時はnullptrです。 */
    AnimationSourceSetting* FindAnimationSourceSetting(const std::string& _clipName);
    /** @brief 指定ファイルをクリップへ読み込み、同名の既存クリップを置き換えます。 @param[in,out] _renderer 操作対象のモデル描画Componentです。 @param[in] _clipName 登録するクリップ名です。 @param[in] _sourcePath 読み込むアニメーションファイルです。 @return 読み込みに成功した場合はtrueです。 */
    bool ApplyAnimationSource(
        ModelRendererComponent& _renderer,
        const std::string& _clipName,
        const std::string& _sourcePath);
    /** @brief 再生中クリップに対応する武器表示設定をプレビューへ適用します。 @param[in,out] _renderer プレビューのモデル描画Componentです。 */
    void ApplyClipAttachmentToPreview(ModelRendererComponent& _renderer);
    /** @brief 選択中クリップの兄弟ファイル導入操作を実行します。 @param[in] _renderer プレビューのモデル描画Componentです。 @param[in] _model 選択中クリップを持つモデルです。 */
    void InstallSelectedClip(ModelRendererComponent& _renderer, Model& _model);
    /** @brief 武器アタッチメントの調整UIを描画します。 @param[in,out] _renderer プレビューのモデル描画Componentです。 @param[in] _model ソケット一覧を持つ本体モデルです。 */
    void DrawAttachmentPanel(ModelRendererComponent& _renderer, Model& _model);
    /** @brief アタッチメント候補モデルのパス一覧を再収集します。 */
    void RefreshAttachmentModelCandidates();
    /** @brief 現在の武器アタッチメント補正を保存します。 @param[in] _renderer 保存対象のモデル描画Componentです。 */
    void SaveAttachment(ModelRendererComponent& _renderer);
    /** @brief 現在の武器姿勢をモデル共通の既定値として保存します。 @param[in] _renderer 保存対象のモデル描画Componentです。 */
    void SaveDefaultWeaponPose(ModelRendererComponent& _renderer);
    /** @brief 保存済み武器アタッチメント補正を再読み込みします。 @param[in] _renderer 再読み込み対象のモデル描画Componentです。 @param[in] _model ソケット一覧を持つ本体モデルです。 */
    void ResetAttachment(ModelRendererComponent& _renderer, Model& _model);
    /** @brief 武器アタッチメント用World3Dギズモの入力を処理します。 */
    void UpdateViewportManipulation();
    /** @brief 武器ギズモの中心と軸基底を求めます。 @param[out] _center ワールド中心です。 @param[out] _basis ワールド基底です。 @return 求められた場合はtrueです。 */
    bool BuildWeaponGizmoFrame(Vector3& _center, GizmoAxisBasis& _basis) const;
    /** @brief 武器アタッチメントの現在姿勢からギズモ描画値を生成します。 @param[out] _desc 生成した描画値です。 @return 描画可能な場合はtrueです。 */
    bool BuildWeaponGizmoDesc(GizmoDrawDesc& _desc) const;
    /** @brief 武器アタッチメントへギズモのドラッグ差分を反映します。 @param[in] _handleId 操作されたハンドル番号です。 @param[in] _desc 操作時の描画値です。 */
    void ApplyWeaponGizmoDrag(int _handleId, const GizmoDrawDesc&);
    /** @brief ボーンギズモの中心と軸基底を求めます。 @param[out] _center ワールド中心です。 @param[out] _basis ワールド基底です。 @return 求められた場合はtrueです。 */
    bool BuildBoneGizmoFrame(Vector3& _center, GizmoAxisBasis& _basis) const;
    /** @brief 現在のギズモ操作について開始姿勢と固定したドラッグ基準を保存します。 @param[in] _handleId 掴んだハンドル番号です。 @param[in] _desc 操作開始時の描画値です。 @return 基準を保存できた場合はtrueです。 */
    bool BeginWorldGizmoDrag(int _handleId, const GizmoDrawDesc& _desc);
    /** @brief 選択ボーンの現在姿勢からギズモ描画値を生成します。 @param[out] _desc 生成した描画値です。 @return 描画可能な場合はtrueです。 */
    bool BuildBoneGizmoDesc(GizmoDrawDesc& _desc) const;
    /** @brief 選択ボーンへギズモのドラッグ差分を反映します。 @param[in] _handleId 操作されたハンドル番号です。 @param[in] _desc 操作時の描画値です。 */
    void ApplyBoneGizmoDrag(int _handleId, const GizmoDrawDesc&);
    /** @brief 指定スクリーン点のスケルトン関節を選択します。 @param[in] _screenPoint メインビューポート上のスクリーン点です。 @return ボーンを選択できた場合はtrueです。 */
    bool PickBone(ImVec2 _screenPoint);
    /** @brief 選択中ボーンの補正UIを描画します。 @param[in,out] _renderer プレビューのモデル描画Componentです。 @param[in] _model スケルトンを持つ本体モデルです。 */
    void DrawBoneCorrectionPanel(ModelRendererComponent& _renderer, Model& _model);

    /**
     * @brief 当たり判定Capsuleの調整UIを描画します。
     * @param[in,out] _renderer 表示補正を反映するRendererです。
     * @param[in] _model 実測値の取得元Modelです。未読み込み時はnullptrです。
     */
    void DrawPlayerBodyPanel(ModelRendererComponent& _renderer, const Model* _model);

    /**
     * @brief 当たり判定Capsuleをワイヤーフレームで描画します。
     */
    void DrawPlayerBodyWire() const;

    /**
     * @brief 現在のCapsule寸法をプレビュー位置と接地オフセットへ反映します。
     * @param[in,out] _renderer 反映先のRendererです。
     */
    void ApplyPlayerBodyToPreview(ModelRendererComponent& _renderer);

    /**
     * @brief モデルの実測全高を表示倍率込みで求めます。
     * @param[in] _model 測定するModelです。
     * @return ワールド単位の全高です。測定できない場合は0を返します。
     */
    float MeasureModelHeight(const Model& _model) const;
    /** @brief 選択中ボーンの補正をストアへ保存します。 @param[in] _renderer 保存対象のモデル描画Componentです。 @param[in] _model スケルトンを持つ本体モデルです。 */
    void SaveBoneCorrection(ModelRendererComponent& _renderer, Model& _model);
    /** @brief 選択中ボーンの補正を保存値または既定値へ戻します。 @param[in,out] _renderer 対象のモデル描画Componentです。 @param[in] _model スケルトンを持つ本体モデルです。 */
    void ResetBoneCorrection(ModelRendererComponent& _renderer, Model& _model);
    /** @brief 表示補正値をコード片へ変換します。 */
    void UpdatePresentationCode();
    /** @brief 現在の表示補正値をストアへ保存します。 */
    void SavePresentation();
    /** @brief 入力パスに対応する表示補正値を再読み込みします。 */
    void ResetPresentation();

private:

    ClientRuntime& m_runtime;
    std::string m_modelPath;
    std::array<char, 512> m_modelPathInput{}; //!< 読み込み実行まで現在のモデル識別子を変更しない入力欄です。
    EditorModelHistoryStore m_modelHistory; //!< 保存済みモデルの選択履歴です。
    std::string m_pendingModelSwitchPath; //!< 未保存確認後に切り替えるモデルパスです。
    bool m_hasPendingModelSwitch = false; //!< モデル切り替え要求が保留されている場合はtrueです。
    std::string m_modelHistoryStatus; //!< モデル履歴の保存結果メッセージです。
    std::filesystem::path m_presentationFilePath = "Data/Models/ModelPresentation.json"; //!< 表示補正の保存先です。
    std::filesystem::path m_animationSourceFilePath = "Data/Models/AnimationClipSource.json"; //!< アニメーションソース指定の保存先です。
    std::filesystem::path m_clipAttachmentFilePath = "Data/Models/ClipAttachment.json"; //!< クリップ別設定の保存先です。
    std::filesystem::path m_attachmentOffsetFilePath = "Data/Models/AttachmentOffset.json"; //!< 既定姿勢の保存先です。
    ObjectId m_previewObjectId = INVALID_OBJECT_ID;
    std::string m_statusMessage;
    bool m_animationSourcesDirty = false; //!< アニメーション登録に未保存の変更がある場合はtrueです。
    AttachmentOffset m_defaultWeaponPose; //!< 編集中の既定姿勢です。
    std::array<std::string, 4> m_savedEditState; //!< 系統別の最後に保存した状態です。
    std::string m_sourceStatus, m_clipStatus, m_poseStatus, m_presentationStatus; //!< 系統別の操作結果です。
    std::string m_presentationCodeText;
    ModelPresentation m_presentation{};
    int m_selectedClipIndex = 0;
    int m_crossfadeClipIndex = 0;
    float m_crossfadeSeconds = 0.15f;
    float m_playbackSpeed = 1.0f;
    float m_scrubTime = 0.0f;
    float m_moveSpeed = 4.0f;
    bool m_isLooping = true;
    bool m_isGroundedOverride = false;
    PlayerJumpAnimationState m_previewJumpAnimation;
    float m_previewJumpHeight = 0.0f;
    float m_previewJumpVelocity = 0.0f;
    float m_previewAimPitchDegrees = 0.0f;
    bool m_isCrouching = false;
    bool m_isAiming = false;
    bool m_isReloading = false;
    bool m_isFacingMoveDirection = false;
    bool m_isScrubbing = false;
    bool m_wasPlayingBeforeScrub = true;
    bool m_showGroundGrid = true;
    bool m_showSkeleton = true;
    bool m_showPlayerBody = true; //!< 当たり判定Capsuleをワイヤー表示する場合はtrueです。
    std::string m_playerBodyStatus; //!< 当たり判定設定の保存結果メッセージです。
    bool m_isVisible = true;
    float m_mainMenuBottom = 0.0f; //!< 直近フレームのメインメニューバー下端です。
    AnimationEditorFixedLayout m_fixedLayout{}; //!< 現フレームの固定パネルと3D操作領域です。
    bool m_isApplyingClipAttachment = true; //!< 再生クリップの保存設定をプレビューへ適用する場合はtrueです。
    std::string m_appliedClipAttachmentClip; //!< 直近で適用したクリップ名です（変化検出用）。
    std::string m_defaultAttachmentModelPath; //!< クリップ設定が空のときに使う既定モデルパスです。
    std::vector<ClipAttachmentSetting> m_clipAttachmentSettings; //!< 編集中のクリップ別設定です。
    std::vector<AnimationSourceSetting> m_animationSourceSettings; //!< 編集中のクリップ別アニメーションソース指定です。
    const Model* m_clipCatalogModel = nullptr; //!< クリップ一覧を構築したモデルです。
    std::vector<std::string> m_clipCatalogSourceNames; //!< キャッシュ更新を判定するモデル登録クリップ名です。
    std::vector<std::string> m_clipCatalog; //!< UIと保存処理で共有する統合済みクリップ一覧です。
    PREVIEW_DRIVE_MODE m_previewDriveMode = PREVIEW_DRIVE_MODE::MANUAL;
    std::string m_previousLocomotionClip = "Idle";
    float m_inputSpeed = 0.0f;
    float m_previewForwardSpeed = 0.0f;
    float m_previewStrafeSpeed = 0.0f;
    bool m_isMoving = false;
    bool m_previewIsGrounded = true;
    bool m_previewIsCrouching = false;
    bool m_previewIsAiming = false;
    bool m_previewIsReloading = false;
    std::string m_requestedClip = "Idle";
    std::string m_playingClip = "Idle";
    std::string m_previewDirection = "停止";
    std::string m_fallbackChainText;
    std::array<char, 512> m_clipSourcePath{};
    std::array<char, 128> m_clipName{};
    std::filesystem::path m_pendingInstallSource;
    std::filesystem::path m_pendingInstallDestination;
    std::vector<std::string> m_attachmentModelCandidates;
    std::vector<std::string> m_animationCandidates;
    std::array<char, 256> m_animationCandidateFilter{};
    std::array<char, 128> m_clipFilter{};
    bool m_autoApplyAnimationSources = true;
    bool m_animationCandidatesTruncated = false;
    int m_selectedAttachmentModelIndex = -1;
    std::array<char, 512> m_attachmentModelPath{};
    GIZMO_MODE m_gizmoMode = GIZMO_MODE::TRANSLATE;
    EditorGizmo m_gizmo;
    GIZMO_TARGET m_gizmoTarget = GIZMO_TARGET::WEAPON;
    GIZMO_SPACE_MODE m_weaponGizmoSpace = GIZMO_SPACE_MODE::LOCAL;
    GIZMO_SPACE_MODE m_boneGizmoSpace = GIZMO_SPACE_MODE::WORLD;
    bool m_isGizmoDragging = false;
    AttachmentOffset m_weaponUndoPose{};
    BoneCorrection m_boneUndoCorrection{};
    bool m_hasWeaponUndo = false;
    bool m_hasBoneUndo = false;
    bool m_wasPlayingBeforeGizmoDrag = true;
    /** @brief 現在のWorld3Dギズモドラッグ開始時の幾何情報です。 */
    WorldGizmoDragState m_worldGizmoDrag{};
    /** @brief World3Dギズモのドラッグ開始情報を保持している場合はtrueです。 */
    bool m_hasWorldGizmoDrag = false;
    /** @brief ドラッグ開始時に固定したカメラ視線方向です。 */
    Vector3 m_dragViewDirection{ 0.0f, 0.0f, 1.0f };
    /** @brief ドラッグ開始時に固定した非転置View行列です。 */
    DirectX::XMFLOAT4X4 m_dragView{};
    /** @brief ドラッグ開始時に固定した非転置Projection行列です。 */
    DirectX::XMFLOAT4X4 m_dragProjection{};
    /** @brief ドラッグ開始時に固定したクライアント領域サイズです。 */
    ImVec2 m_dragScreenSize{};
    /** @brief ドラッグ開始時に固定したビューポート原点です。 */
    ImVec2 m_dragViewportOffset{};
    int m_selectedBoneIndex = -1;
    BoneCorrection m_selectedBoneCorrection{};
};
