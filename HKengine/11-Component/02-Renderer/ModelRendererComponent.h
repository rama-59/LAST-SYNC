#pragma once

#include <memory>
#include <optional>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "13-Render/Core/ModelPresentation.h"
#include "RendererComponent.h"
#include "13-Render/Core/ModelShader.h"

class Model;
class SkinnedModelInstance;
struct AttachmentOffset;

/**
 * @brief GameObjectをassimpで読み込んだModelとして描画するComponentです。
 */
class ModelRendererComponent final : public RendererComponent
{
public:
    /** @brief 姿勢を一括適用しソケットを解決します。 @param[in] _key 識別名です。 @param[in] _pose 適用姿勢です。 */
    void ApplyAttachmentPose(const std::string& _key, const AttachmentOffset& _pose);
    /** @brief 現在の姿勢を取得します。 @param[in] _key 識別名です。 @return 現在の姿勢です。 */
    AttachmentOffset GetAttachmentPose(const std::string& _key) const;
    /** @brief 装備の照準軸と支点、現在フレームの補正結果です。 */
    struct AttachmentAim
    {
        Vector3 m_localForward;
        Vector3 m_localPivot;
        Vector3 m_worldDirection{};
        std::optional<DirectX::SimpleMath::Matrix> m_skeletonPose;
    };

    /** @brief スキンモデルのボーンへ追従させる付属モデルです。 */
    struct Attachment
    {
        std::shared_ptr<Model> m_model; //!< 描画する付属モデルです。
        std::string m_socketBoneName; //!< 追従先のボーン名です。
        int m_socketBoneIndex = -1; //!< 解決済みのボーン添字です。未解決なら-1です。
        Vector3 m_positionOffset{}; //!< ボーンローカルの位置補正です。
        Vector3 m_rotationEulerDegrees{}; //!< ボーンローカルの回転補正です（XYZ順）。
        float m_uniformScale = 1.0f; //!< 付属モデルの一様倍率です。
        std::string m_modelPath; //!< 描画する付属モデルの入力パスです。
        bool m_isInheritingBodyScale = true; //!< 本体の表示スケールを継承する場合はtrueです。
        bool m_isVisible = false; //!< 描画する場合はtrueです。
        std::optional<AttachmentAim> m_aim; //!< 照準時に向きを合わせる装備の設定です。
        std::optional<Vector3> m_leftPalmContact; //!< 左手を追従させる装備ローカルの接点です。
    };

    /**
     * @brief ModelRendererComponentを生成します。
     */
    ModelRendererComponent();

    /**
     * @brief ModelRendererComponentを破棄します。
     */
    ~ModelRendererComponent() override;

    /**
     * @brief モデルファイルを読み込んで描画対象に設定します。
     * @param[in] _filePath 読み込むモデルファイルのパスです。
     * @param[in] _scale モデル全体に掛ける拡大率です。
     * @param[in] _flip 左手座標系へ変換する場合はtrueです。
     * @param[in] _simple ボーンを使わない簡易読み込みを行う場合はtrueです。
     * @param[in] _autoPlayFirstClip 読込後に最初のクリップを再生する場合はtrueです。
     * @param[in] _siblingClipNames 呼び出し側が指定する追加クリップ名です。
     * @param[in] _onProgress 重い読み込み処理の前後で呼ぶ進捗処理です。
     * @return 読み込みに成功した場合はtrueを返します。
     */
    bool Load(
        const std::string& _filePath,
        float _scale = 1.0f,
        bool _flip = true,
        bool _simple = false,
        bool _autoPlayFirstClip = true,
        std::span<const std::string_view> _siblingClipNames = {},
        std::function<void()> _onProgress = {});

    /** @brief 追加クリップを共有Modelへ読み込みます。 @param[in] _filePath アニメーションファイルです。 @param[in] _name クリップ名です。 @param[in] _flip 左手座標へ変換する場合はtrueです。 @param[in] _replaceExisting 同名クリップを置き換える場合はtrueです。 @return 成功時はtrueです。 */
    bool LoadAnimation(
        const std::string& _filePath,
        const std::string& _name,
        bool _flip = true,
        bool _replaceExisting = false);
    /** @brief 本体モデルと同じ場所にある指定クリップを規約名で追加します。 @param[in] _clipNames 追加するクリップ名です。 @param[in] _onProgress 各クリップ処理の前後で呼ぶ進捗処理です。 @return 追加または再利用に成功した場合はtrueです。 */
    bool LoadSiblingAnimationClips(std::span<const std::string_view> _clipNames, std::function<void()> _onProgress = {});
    /** @brief 読み込み済み描画資源を共有し、個別の再生状態を作成します。 @param[in] _source 事前に読み込んだ描画コンポーネントです。 @return 描画モデルを共有できた場合はtrueです。 */
    bool ShareLoadedResources(const ModelRendererComponent& _source);
    /** @brief 指定開始時刻からクリップを即時再生します。 @param[in] _name クリップ名です。 @param[in] _loop ループする場合はtrueです。 @param[in] _startTimeSeconds 開始時刻です。 @param[in] _clipSpeed クリップ固有の速度倍率です。 @return 成功時はtrueです。 */
    bool PlayClip(const std::string& _name, bool _loop = true, double _startTimeSeconds = 0.0, float _clipSpeed = 1.0f);
    /** @brief 指定秒でクリップをクロスフェードします。 @param[in] _name 遷移先です。 @param[in] _loop ループする場合はtrueです。 @param[in] _seconds 遷移秒数です。 @param[in] _startTimeSeconds 遷移先の開始時刻です。 @param[in] _clipSpeed 遷移先クリップ固有の速度倍率です。 @return 遷移開始時はtrueです。 */
    bool CrossFadeTo(const std::string& _name, bool _loop = true, float _seconds = 0.15f, double _startTimeSeconds = 0.0, float _clipSpeed = 1.0f);
    /** @brief 初期再生クリップを決定します。 @param[in] _clipNames 登録順のクリップ名です。 @return Idle優先で選んだ名前、なければ空文字列です。 */
    static std::string ResolveInitialClip(const std::vector<std::string>& _clipNames);
    /** @brief 1体分のアニメーションを進めます。 @param[in] _deltaTime 経過秒数です。 */
    void AdvanceAnimation(float _deltaTime);
    /** @brief アニメーション更新の一時停止状態を設定します。 @param[in] _isPlaying 再生を継続する場合はtrueです。 */
    void SetAnimationPlaying(bool _isPlaying);
    /** @brief アニメーション更新が有効か確認します。 @return 再生中ならtrueです。 */
    bool IsAnimationPlaying() const;
    /** @brief スキンモデルか確認します。 @return スキンインスタンスがあればtrueです。 */
    bool IsSkinned() const;
    /** @brief スキンインスタンスを取得します。 @return 非スキンならnullptrです。 */
    SkinnedModelInstance* Skin();
    /** @brief スキンインスタンスを読み取り専用で取得します。 @return 非スキンならnullptrです。 */
    const SkinnedModelInstance* Skin() const;

    /**
     * @brief 読み込み済みのModelを共有して描画対象に設定します。
     * @param[in] _model 描画するModelです。
     */
    void SetModel(const std::shared_ptr<Model>& _model);

    /**
     * @brief 描画対象のModelを取得します。
     * @return 描画対象のModelを返します。未設定の場合はnullptrを返します。
     */
    const std::shared_ptr<Model>& GetModel() const;

    /**
     * @brief 最後に読み込みへ成功した入力パスを取得します。
     * @return エディタの再読み込み判定に使う入力パスです。
     */
    const std::string& GetSourcePath() const;

    /**
     * @brief モデル固有の表示補正値を設定します。
     * @param[in] _presentation 設定する表示補正値です。
     */
    void SetPresentation(const ModelPresentation& _presentation);

    /**
     * @brief モデル固有の表示補正値を取得します。
     * @return 現在の表示補正値です。
     */
    const ModelPresentation& GetPresentation() const;

    /** @brief 付属モデルを登録します。 @param[in] _key 識別名です。 @param[in] _modelPath モデルパスです。 @param[in] _socketBoneName 追従先ボーン名です。 @return 登録できた場合はtrueです。 */
    bool AddAttachment(
        const std::string& _key,
        const std::string& _modelPath,
        const std::string& _socketBoneName);
    /** @brief 付属モデルのモデルファイルを差し替えます。 @param[in] _key 識別名です。 @param[in] _modelPath 新しいモデルパスです。 @return 差し替えに成功した場合はtrueです。 */
    bool SetAttachmentModel(const std::string& _key, const std::string& _modelPath);
    /** @brief 付属モデルの表示可否を設定します。 @param[in] _key 識別名です。 @param[in] _isVisible 表示する場合はtrueです。 */
    void SetAttachmentVisible(const std::string& _key, bool _isVisible);
    /** @brief 付属モデルの設定を取得します。 @param[in] _key 識別名です。 @return 見つからない場合はnullptrです。 */
    Attachment* FindAttachment(const std::string& _key);
    /** @brief 付属モデルの設定を読み取り専用で取得します。 @param[in] _key 識別名です。 @return 見つからない場合はnullptrです。 */
    const Attachment* FindAttachment(const std::string& _key) const;

    // 描画中の付属モデルのローカル座標を、現在のアニメーション姿勢でワールド座標へ変換します。
    bool TryGetAttachmentWorldPoint(const std::string& _key, const Vector3& _localPoint, Vector3& _worldPoint) const;

    /** @brief 現在姿勢の本体と表示中の装備を包含する境界を取得します。 @param[out] _out ワールド描画境界です。 @return 選択中や境界を保証できない場合はfalseです。 */
    bool TryGetWorldDrawBounds(DirectX::BoundingBox& _out) const override;
    /** @brief 現在の本体描画境界内の点を取得します。 @param[out] _out 事前判定に使うワールド座標です。 @return 求められない場合はfalseです。 */
    bool TryGetDrawBoundsProbe(DirectX::XMFLOAT3& _out) const;

    /**
     * @brief 所有元GameObjectのTransformでModelを描画します。
     */
    void Draw() const override;

    /** @brief 指定した輪郭色と透過率で、本体と付属モデルを同じ姿勢で描画します。 */
    void DrawWithStyle(const ModelShader::SurfaceStyle& _style) const;

    /**
     * @brief 静的またはスキン用の深度シェーダーでモデルを描画します。
     */
    void DrawShadowDepth() const override;

private:
    /** @brief 登録済みアタッチメントを本体描画または影深度へ描画します。 @param[in] _scaledWorld 表示補正を含む本体ワールド行列です。 @param[in] _drawShadowDepth 影深度を描画する場合はtrueです。 */
    void DrawAttachments(const DirectX::XMMATRIX& _scaledWorld, bool _drawShadowDepth, const ModelShader::SurfaceStyle& _style = {}) const;
    bool TryMakeAttachmentWorldMatrix(const Attachment& _attachment, const DirectX::XMMATRIX& _scaledWorld,
        DirectX::XMMATRIX& _attachmentWorld) const;
    /** @brief モデルパスに対応するボーン補正をスキンインスタンスへ読み込みます。 */
    void LoadBoneCorrections();

    std::shared_ptr<Model> m_model; //!< 描画対象のModelです。
    std::unique_ptr<SkinnedModelInstance> m_skin; //!< 1体分の姿勢とGPUパレットです。
    std::string m_sourcePath; //!< DataPathResolverへ渡す前の入力パスです。
    bool m_autoPlayFirstClip = true; //!< 最初のクリップを自動再生する場合はtrueです。
    bool m_isAnimationPlaying = true; //!< アニメーション更新を継続する場合はtrueです。
    ModelPresentation m_presentation{}; //!< モデル固有の表示補正値です。
    std::vector<std::pair<std::string, Attachment>> m_attachments; //!< 登録済みの付属モデルです。
};
