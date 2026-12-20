#pragma once

#include <DirectXMath.h>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "Shader.h"
#include "MeshBuffer.h"
#include "Texture.h"
#include "ModelDrawBounds.h"
#include "assimp/Importer.hpp"
#include "assimp/cimport.h"
#include "assimp/matrix4x4.h"
#include "assimp/postprocess.h"
#include "assimp/scene.h"
#include "03-Math/Quaternion.h"
#include "03-Math/Vector.h"

using namespace DirectX;
using namespace DirectX::SimpleMath;

namespace ModelImportFlags
{
    /**
     * @brief モデル種別と座標系設定からAssimp後処理フラグを合成します。
     * @param[in] _simpleMode 簡易読み込みを使う場合はtrueです。
     * @param[in] _flipToLeftHanded 左手座標系へ変換する場合はtrueです。
     * @param[in] _preTransformVertices 静的メッシュのノード変換を頂点へベイクする場合はtrueです。
     * @param[in] _hasSkin スキン付きメッシュの場合はtrueです。
     * @return Assimpへ渡す後処理フラグです。
     */
    inline unsigned int BuildPostProcessFlags(
        bool _simpleMode,
        bool _flipToLeftHanded,
        bool _preTransformVertices,
        bool _hasSkin = false)
    {
        unsigned int flags = 0;
        if (_simpleMode)
        {
            flags = aiProcess_Triangulate
                | aiProcess_CalcTangentSpace
                | aiProcess_JoinIdenticalVertices
                | aiProcess_FlipUVs;
        }
        else
        {
            flags = aiProcessPreset_TargetRealtime_MaxQuality
                | aiProcess_CalcTangentSpace
                | aiProcess_PopulateArmatureData;
        }

        if (!_hasSkin && (_simpleMode || _preTransformVertices))
        {
            flags |= aiProcess_PreTransformVertices;
        }
        if (_flipToLeftHanded)
        {
            if (_simpleMode)
            {
                flags |= aiProcess_MakeLeftHanded;
            }
            else
            {
                flags |= aiProcess_ConvertToLeftHanded;
            }
        }
        return flags;
    }
}

/** @brief assimpから読み込んだ不変のメッシュとマテリアルを保持します。 */
class Model
{
public:
    /** @brief GPUへ転送する頂点形式です。宣言順はシェーダー入力と一致させます。 */
    struct Vertex
    {
        DirectX::XMFLOAT3 m_pos;
        DirectX::XMFLOAT3 m_normal;
        DirectX::XMFLOAT2 m_uv;
        DirectX::XMFLOAT3 m_tangent;
        int m_boneIndex[4];
        float m_boneWeight[4];
        int m_boneCount = 0;
    };
    /** @brief 1つのassimpマテリアルを表します。 */
    struct Material
    {
        DirectX::XMFLOAT4 m_diffuse;
        DirectX::XMFLOAT4 m_ambient;
        DirectX::XMFLOAT4 m_specular;
        std::shared_ptr<Texture> m_texture;
        std::shared_ptr<Texture> m_normalTexture;
    };
    using Materials = std::vector<Material>;
    /** @brief ピクセルシェーダーb2と同じ48バイトのマテリアル定数です。 */
    struct CBMaterial
    {
        DirectX::XMFLOAT4 m_diffuse;
        DirectX::XMFLOAT4 m_ambient;
        DirectX::XMFLOAT4 m_flags;
    };
    /** @brief 描画メッシュと対応マテリアル番号です。 */
    struct Mesh
    {
        std::shared_ptr<MeshBuffer> m_mesh;
        unsigned int m_materialID;
    };
    using Meshes = std::vector<Mesh>;
    /** @brief 1つのボーンの共有スケルトン定義です。 */
    struct SkeletonBone
    {
        std::string m_name;
        int m_parentIndex = -1;
        SimpleMath::Matrix m_bindLocal{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        SimpleMath::Matrix m_offset{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        bool m_hasVertexWeight = false;
    };

    /** @brief 1つの姿勢キーです。 */
    struct VectorKey
    {
        double m_timeSeconds = 0.0;
        DirectX::XMFLOAT3 m_value{};
    };

    /** @brief 1つの回転キーです。 */
    struct QuaternionKey
    {
        double m_timeSeconds = 0.0;
        DirectX::XMFLOAT4 m_value{ 0.0f, 0.0f, 0.0f, 1.0f };
    };

    /** @brief 1ボーン分のアニメーションチャンネルです。 */
    struct AnimationChannel
    {
        std::vector<VectorKey> m_positions;
        std::vector<QuaternionKey> m_rotations;
        std::vector<VectorKey> m_scales;
    };

    /** @brief Modelが共有する不変のアニメーションクリップです。 */
    struct AnimationClip
    {
        std::string m_name;
        double m_durationSeconds = 0.0;
        std::vector<AnimationChannel> m_channels;
    };

public:
    /** @brief 空のModelを生成します。 */
    Model();
    /** @brief ModelとassimpシーンをRAIIで破棄します。 */
    ~Model() = default;
    /** @brief 描画に使う頂点シェーダーを設定します。 @param[in] _vertexShader 頂点シェーダーです。 */
    void SetVertexShader(VertexShader* _vertexShader);
    /** @brief 描画に使うピクセルシェーダーを設定します。 @param[in] _pixelShader ピクセルシェーダーです。 */
    void SetPixelShader(PixelShader* _pixelShader);
    /** @brief メッシュ数を取得します。 @return 保持するメッシュ数です。 */
    unsigned int GetMeshNum() const;
    /**
     * @brief モデルファイルを読み込みGPUリソースを作成します。
     * @param[in] _file 読み込むモデルファイルです。
     * @param[in] _scaleBase モデル固有の基準倍率です。
     * @param[in] _flip 左手座標へ変換する場合はtrueです。
     * @param[in] _simple 簡易後処理を使う場合はtrueです。
     * @param[in] _preTransformVertices 静的メッシュのノード変換を頂点へベイクする場合はtrueです。
     * @param[in] _onProgress CPU読み込み中に呼び出し側スレッドで実行する進捗処理です。
     * @return 読み込みに成功した場合はtrueです。
     */
    bool Load(
        const char* _file,
        float _scaleBase = 1.0f,
        bool _flip = false,
        bool _simple = false,
        bool _preTransformVertices = false,
        std::function<void()> _onProgress = {});
    /**
     * @brief GPUリソースを作らず、スケルトンと埋め込みアニメーションだけを読み込みます。
     * @param[in] _file 読み込むモデルファイルです。
     * @param[in] _flip 左手座標へ変換する場合はtrueです。
     * @return 読み込みに成功した場合はtrueです。
     */
    bool LoadAnimationOnly(const char* _file, bool _flip = true);
    /**
     * @brief 外部ファイルの先頭アニメーションを共有クリップとして読み込みます。
     * @param[in] _fileName 読み込むアニメーションファイルです。
     * @param[in] _name 登録するクリップ名です。
     * @param[in] _flip 左手座標へ変換する場合はtrueです。
     * @return 読み込みに成功した場合はtrueです。
     */
    bool LoadAnimation(
        const char* _fileName,
        const char* _name,
        bool _flip,
        bool _replaceExisting = false);
    /** @brief 同じ入力元の共有クリップを再利用し、必要な場合だけ読み込みます。 @param[in] _fileName アニメーションファイルです。 @param[in] _name 登録名です。 @param[in] _flip 左手座標へ変換する場合はtrueです。 @return 登録済みまたは読み込み成功ならtrueです。 */
    bool EnsureAnimationLoaded(const char* _fileName, const char* _name, bool _flip);
    /** @brief 共有クリップの入力元を確認します。 @param[in] _fileName アニメーションファイルです。 @param[in] _name 登録名です。 @param[in] _flip 左手座標へ変換する場合はtrueです。 @return 同じ入力元で読み込み済みならtrueです。 */
    bool IsAnimationLoadedFrom(const char* _fileName, const char* _name, bool _flip) const;
    /**
     * @brief 設定済みシェーダーで全メッシュを描画します。
     * @param[in] _texSlot テクスチャスロットです。負数なら設定しません。
     * @param[in] _materialCBSlot マテリアル定数バッファのスロットです。
     */
    void Draw(int _texSlot = 0, unsigned int _materialCBSlot = 2, bool _bindShaders = true);

    /**
     * @brief 深度専用頂点シェーダーで全メッシュを描画します。
     * @param[in] _vertexShader 深度専用頂点シェーダーです。
     * @param[in] _bindShader 頂点シェーダーをここでバインドする場合はtrueです。
     *                       ボーンパレットを先に設定した場合はfalseにしてください。
     */
    void DrawShadowDepth(VertexShader* _vertexShader, bool _bindShader = true);

    /** @brief モデル読み込み時の基準倍率を取得します。 @return 基準倍率です。 */
    float GetScaleBase() const;

    /**
     * @brief バインドポーズのAABB下限を取得します。
     * @return モデル空間での最小座標です。読み込み前は原点を返します。
     */
    const DirectX::XMFLOAT3& GetBoundsMin() const;

    /**
     * @brief バインドポーズのAABB上限を取得します。
     * @return モデル空間での最大座標です。読み込み前は原点を返します。
     */
    const DirectX::XMFLOAT3& GetBoundsMax() const;

    /**
     * @brief バインドポーズのAABBを取得済みか確認します。
     * @return 頂点から算出済みならtrueです。
     */
    bool HasBounds() const;
    /** @brief 描画頂点と現在のパレットを包含する境界を取得します。 @param[in] _world 描画ワールド行列です。 @param[in] _palette スキン描画の行列列です。空なら静的描画です。 @param[out] _out ワールド境界です。 @return 安全に算出できた場合はtrueです。 */
    bool TryGetWorldDrawBounds(const DirectX::XMMATRIX& _world,
        std::span<const SimpleMath::Matrix> _palette, DirectX::BoundingBox& _out) const;
    /** @brief 描画境界内の事前判定点を取得します。 @param[in] _world 描画行列です。 @param[in] _palette 空なら静的描画です。 @param[out] _out 境界内の点です。 @return 取得できた場合はtrueです。 */
    bool TryGetDrawBoundsProbe(const DirectX::XMMATRIX& _world,
        std::span<const SimpleMath::Matrix> _palette, DirectX::XMFLOAT3& _out) const;
    /** @brief 頂点ウェイトを持つモデルか確認します。 @return スキンモデルならtrueです。 */
    bool HasSkin() const;
    /** @brief 共有スケルトンを取得します。 @return DFS順のボーン配列です。 */
    const std::vector<SkeletonBone>& GetSkeleton() const;
    /** @brief ボーン名から共有スケルトン上の添字を引きます。 @param[in] _name ボーン名です。 @return 見つからない場合は-1です。 */
    int FindBoneIndex(const std::string& _name) const;
    /** @brief 共有クリップを名前で取得します。 @param[in] _name クリップ名です。 @return 未登録ならnullptrです。 */
    const AnimationClip* FindClip(const std::string& _name) const;
    /** @brief 登録順のクリップ名一覧を取得します。 @return クリップ名配列です。 */
    const std::vector<std::string>& GetClipNames() const;
    /** @brief 指定クリップの有効チャンネル数を取得します。 @param[in] _name クリップ名です。 @return キーを持つチャンネル数です。 */
    std::size_t GetClipChannelCount(const std::string& _name) const;
    /** @brief 指定クリップの可動チャンネル数を取得します。 @param[in] _name クリップ名です。 @return 異なるキーを持つチャンネル数です。 */
    std::size_t GetClipMovingChannelCount(const std::string& _name) const;
    /** @brief ルート変換の逆行列を取得します。 @return スキニングの最終補正行列です。 */
    const SimpleMath::Matrix& GetGlobalInverse() const;

private:
    /** @brief メッシュ・マテリアル・スケルトン・クリップ・Boundsを未読込の既定値へ戻します。 */
    void ResetLoadedState();
    /** @brief assimpノードをDFS順でスケルトンへ追加します。 @param[in] _node 対象ノードです。 @param[in] _parentIndex 親番号です。 */
    void BuildSkeleton(const aiNode* _node, int _parentIndex);
    /** @brief assimpアニメーションを共有クリップへ変換します。 @param[in] _animation 変換元です。 @param[in] _name 登録名です。 @return 変換できた場合はtrueです。 */
    bool BuildAnimationClip(
        const aiAnimation& _animation,
        const std::string& _name,
        bool _replaceExisting = false,
        const aiNode* _sourceRoot = nullptr,
        bool _retargetExternal = false);
    /** @brief assimp行列をSimpleMath行列へ変換します。 @param[in] _matrix 変換元です。 @return 変換後の行列です。 */
    static DirectX::SimpleMath::Matrix ConvertMatrix(const aiMatrix4x4& _matrix);
private:
    Assimp::Importer m_importer;
    const aiScene* m_pScene = nullptr;
    std::vector<SkeletonBone> m_skeleton;
    std::unordered_map<std::string, std::size_t> m_boneIndices;
    std::unordered_map<std::string, AnimationClip> m_clips;
    struct AnimationSource
    {
        std::string m_path;
        bool m_flip = false;
    };
    std::unordered_map<std::string, AnimationSource> m_animationSources;
    std::vector<std::string> m_clipOrder;
    SimpleMath::Matrix m_globalInverse{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    Meshes m_meshes;
    Materials m_materials;
    VertexShader* m_pVS = nullptr;
    PixelShader* m_pPS = nullptr;
    float m_scaleBase = 1.0f;
    //! バインドポーズAABBの下限です。読み込み時に頂点から求めます。
    DirectX::XMFLOAT3 m_boundsMin{ 0.0f, 0.0f, 0.0f };
    //! バインドポーズAABBの上限です。読み込み時に頂点から求めます。
    DirectX::XMFLOAT3 m_boundsMax{ 0.0f, 0.0f, 0.0f };
    bool m_hasBounds = false; //!< AABBを算出済みならtrueです。
    ModelDrawBounds::Cache m_drawBounds; //!< 実際にGPUへ渡した頂点と重みの共有境界です。
    std::string m_sourcePath;
};
