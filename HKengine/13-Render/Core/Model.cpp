#include "Model.h"

#include <algorithm>
#include <assimp/config.h>
#include <assimp/postprocess.h>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <future>
#include <limits>
#include <string_view>

#include "02-Debug/Logger.h"
#include "10-Resource/ResourcePaths.h"
#include "10-Resource/TextureCache.h"
#include "ModelSkinning.h"

namespace
{
    // assimpのベクトルキーに異なる値が含まれるか確認する関数
    bool HasDistinctVectorKeys(const aiVectorKey* _keys, unsigned int _keyCount)
    {
        if (_keys == nullptr || _keyCount < 2)
        {
            return false;
        }
        const aiVector3D& first = _keys[0].mValue;
        for (unsigned int keyIndex = 1; keyIndex < _keyCount; ++keyIndex)
        {
            const aiVector3D& value = _keys[keyIndex].mValue;
            if (value.x != first.x || value.y != first.y || value.z != first.z)
            {
                return true;
            }
        }
        return false;
    }

    // assimpの回転キーに異なる値が含まれるか確認する関数
    bool HasDistinctQuaternionKeys(const aiQuatKey* _keys, unsigned int _keyCount)
    {
        if (_keys == nullptr || _keyCount < 2)
        {
            return false;
        }
        const aiQuaternion& first = _keys[0].mValue;
        for (unsigned int keyIndex = 1; keyIndex < _keyCount; ++keyIndex)
        {
            const aiQuaternion& value = _keys[keyIndex].mValue;
            if (value.x != first.x || value.y != first.y
                || value.z != first.z || value.w != first.w)
            {
                return true;
            }
        }
        return false;
    }

    // assimpアニメーションに可動キーが含まれるか確認する関数
    bool HasMovingKeys(const aiAnimation& _animation)
    {
        for (unsigned int channelIndex = 0; channelIndex < _animation.mNumChannels; ++channelIndex)
        {
            const aiNodeAnim* channel = _animation.mChannels[channelIndex];
            if (channel != nullptr
                && (HasDistinctVectorKeys(channel->mPositionKeys, channel->mNumPositionKeys)
                    || HasDistinctQuaternionKeys(channel->mRotationKeys, channel->mNumRotationKeys)
                    || HasDistinctVectorKeys(channel->mScalingKeys, channel->mNumScalingKeys)))
            {
                return true;
            }
        }
        return false;
    }

    // 共有クリップチャンネルにキーが存在するか確認する関数
    bool HasKeys(const Model::AnimationChannel& _channel)
    {
        return !_channel.m_positions.empty() || !_channel.m_rotations.empty() || !_channel.m_scales.empty();
    }

    // 共有クリップチャンネルに異なるキーが存在するか確認する関数
    bool IsMoving(const Model::AnimationChannel& _channel)
    {
        if (_channel.m_positions.size() >= 2)
        {
            const DirectX::XMFLOAT3& first = _channel.m_positions.front().m_value;
            for (const Model::VectorKey& key : _channel.m_positions)
            {
                if (key.m_value.x != first.x || key.m_value.y != first.y || key.m_value.z != first.z)
                {
                    return true;
                }
            }
        }
        if (_channel.m_rotations.size() >= 2)
        {
            const DirectX::XMFLOAT4& first = _channel.m_rotations.front().m_value;
            for (const Model::QuaternionKey& key : _channel.m_rotations)
            {
                if (key.m_value.x != first.x || key.m_value.y != first.y
                    || key.m_value.z != first.z || key.m_value.w != first.w)
                {
                    return true;
                }
            }
        }
        if (_channel.m_scales.size() >= 2)
        {
            const DirectX::XMFLOAT3& first = _channel.m_scales.front().m_value;
            for (const Model::VectorKey& key : _channel.m_scales)
            {
                if (key.m_value.x != first.x || key.m_value.y != first.y || key.m_value.z != first.z)
                {
                    return true;
                }
            }
        }
        return false;
    }

    // 指定名のノードを深さ優先で探す関数
    const aiNode* FindNodeByName(const aiNode* _node, const char* _name)
    {
        if (_node == nullptr || _name == nullptr)
        {
            return nullptr;
        }
        if (std::string_view(_node->mName.C_Str()) == _name)
        {
            return _node;
        }
        for (unsigned int childIndex = 0; childIndex < _node->mNumChildren; ++childIndex)
        {
            const aiNode* found = FindNodeByName(_node->mChildren[childIndex], _name);
            if (found != nullptr)
            {
                return found;
            }
        }
        return nullptr;
    }

    // 行列を安全にSRTへ分解する関数
    bool TryDecompose(const DirectX::SimpleMath::Matrix& _matrix, DirectX::SimpleMath::Vector3& _scale, DirectX::SimpleMath::Quaternion& _rotation, DirectX::SimpleMath::Vector3& _translation)
    {
        _scale = { 1.0f, 1.0f, 1.0f };
        _rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
        _translation = {};
        DirectX::SimpleMath::Matrix mutableMatrix = _matrix;
        return mutableMatrix.Decompose(_scale, _rotation, _translation);
    }

    // バインド姿勢差分の回転を対象ボーンの座標系へ移す関数
    DirectX::SimpleMath::Quaternion RetargetRotation(const DirectX::SimpleMath::Quaternion& _sourceBindRotation, const DirectX::SimpleMath::Quaternion& _sourceAnimatedRotation, const DirectX::SimpleMath::Quaternion& _targetBindRotation)
    {
        DirectX::SimpleMath::Quaternion inverseSourceBind;
        _sourceBindRotation.Inverse(inverseSourceBind);
        return _targetBindRotation * inverseSourceBind * _sourceAnimatedRotation;
    }

    // 行列値が誤差範囲で一致するか確認する関数
    bool IsNearlySameMatrix(const DirectX::SimpleMath::Matrix& _left, const DirectX::SimpleMath::Matrix& _right)
    {
        constexpr float EPSILON = 0.0001f;
        for (std::size_t row = 0; row < 4; ++row)
        {
            for (std::size_t column = 0; column < 4; ++column)
            {
                if (std::abs(_left.m[row][column] - _right.m[row][column]) > EPSILON)
                {
                    return false;
                }
            }
        }
        return true;
    }

    /**
     * @brief Assimpマテリアルから指定種類のテクスチャを読み込みます。
     * @param[in] _material 読み込み元マテリアルです。
     * @param[in] _textureType 読み込むテクスチャ種類です。
     * @param[in] _label ログに表示するテクスチャの種類です。
     * @param[in] _modelFile モデルファイルのパスです。
     * @param[in] _scene 埋め込みテクスチャを含むAssimpシーンです。
     * @return 読み込めたテクスチャ、またはnullptrです。
     */
    std::shared_ptr<Texture> LoadMaterialTexture(
        const aiMaterial& _material,
        aiTextureType _textureType,
        const char* _label,
        const char* _modelFile,
        const aiScene* _scene)
    {
        aiString texturePath;
        if (_material.GetTexture(_textureType, 0, &texturePath) != AI_SUCCESS)
        {
            return nullptr;
        }

        const std::string textureName = texturePath.C_Str();
        std::string lowerTextureName = textureName;
        std::transform(
            lowerTextureName.begin(), lowerTextureName.end(), lowerTextureName.begin(),
            [](unsigned char _character)
            {
                return static_cast<char>(std::tolower(_character));
            });
        if (lowerTextureName.ends_with(".psd"))
        {
            Logger::Warning(
                "[Model] " + std::string(_label) + " PSD texture is not supported. Texture = "
                + textureName);
            return nullptr;
        }

        unsigned int embeddedIndex = 0;
        if (ResourcePaths::TryParseEmbeddedTextureIndex(textureName, embeddedIndex))
        {
            if (_scene == nullptr || embeddedIndex >= _scene->mNumTextures)
            {
                Logger::Warning(
                    "[Model] " + std::string(_label) + " embedded texture index is out of range. Texture = "
                    + textureName);
                return nullptr;
            }

            const aiTexture* embeddedTexture = _scene->mTextures[embeddedIndex];
            if (embeddedTexture != nullptr && embeddedTexture->mHeight == 0)
            {
                const std::string cacheKey =
                    ResourcePaths::NormalizeKey(std::filesystem::path(_modelFile))
                    + '*' + std::to_string(embeddedIndex);
                return TextureCache::GetOrLoadEmbedded(
                    cacheKey, embeddedTexture->pcData, embeddedTexture->mWidth);
            }

            Logger::Warning(
                "[Model] " + std::string(_label) + " uncompressed embedded texture is not supported. Texture = "
                + textureName);
            return nullptr;
        }

        for (const std::filesystem::path& candidate :
            ResourcePaths::BuildTextureCandidates(_modelFile, textureName))
        {
            std::shared_ptr<Texture> texture = TextureCache::GetOrLoad(candidate);
            if (texture)
            {
                return texture;
            }
        }

        // Mixamo FBXは、埋め込みテクスチャを *N ではなく元ファイル名で参照することがあります。
        // ディスク候補を試した後にAssimpの名前検索を行い、埋め込み画像を失わないようにします。
        const aiTexture* namedEmbeddedTexture = nullptr;
        if (_scene != nullptr)
        {
            namedEmbeddedTexture = _scene->GetEmbeddedTexture(textureName.c_str());
        }
        if (namedEmbeddedTexture != nullptr)
        {
            if (namedEmbeddedTexture->mHeight == 0)
            {
                const std::string cacheKey =
                    ResourcePaths::NormalizeKey(std::filesystem::path(_modelFile))
                    + "*name:" + textureName;
                std::shared_ptr<Texture> texture = TextureCache::GetOrLoadEmbedded(
                    cacheKey,
                    namedEmbeddedTexture->pcData,
                    namedEmbeddedTexture->mWidth);
                if (texture)
                {
                    Logger::Info(
                        "[Model] Embedded texture resolved by name. Texture = " + textureName);
                    return texture;
                }
            }
            else
            {
                Logger::Warning(
                    "[Model] Named embedded texture is uncompressed and unsupported. Texture = "
                    + textureName);
                return nullptr;
            }
        }

        Logger::Warning(
            "[Model] " + std::string(_label) + " texture load failed. Texture = " + textureName);
        return nullptr;
    }
}

Model::Model()
	: m_pVS(nullptr)
	, m_pPS(nullptr)
{}

void Model::SetVertexShader(VertexShader* _vertexShader)
{
	m_pVS = _vertexShader;
}
void Model::SetPixelShader(PixelShader* _pixelShader)
{
	m_pPS = _pixelShader;
}

uint32_t Model::GetMeshNum() const
{
	return static_cast<uint32_t>(m_meshes.size());
}

bool Model::Load(
	const char* _file,
	float _scaleBase,
	bool _flip,
	bool _simpleMode,
	bool _preTransformVertices,
	std::function<void()> _onProgress)
{
	if (_file == nullptr || *_file == '\0')
	{
		Logger::Error("[Model] Model path is empty.");
		return false;
	}
	ResetLoadedState();
	// 途中で失敗した場合は、部分的に作ったメッシュや前回のBoundsを残さず未読込状態へ戻します。
	struct FailureReset
	{
		Model& m_model;
		bool m_isCommitted = false;
		~FailureReset()
		{
			if (!m_isCommitted)
			{
				m_model.ResetLoadedState();
			}
		}
	} failureReset{ *this };
	m_sourcePath = _file;
	m_scaleBase = _scaleBase;

	// FBXのPreRotation等をボーンノードへbakeし、$AssimpFbx$補助ノードを作らせません。
	// 補助ノードはアニメチャンネルを持たず、左手変換で分解不能な行列になりやすく、
	// メッシュ側とアニメ側でノード階層が食い違う原因になります。
	m_importer.SetPropertyInteger(AI_CONFIG_IMPORT_FBX_PRESERVE_PIVOTS, 0);
	// 縮退した点・線プリミティブをtriangle-listへ渡さないようAssimp側でも除去します。
	m_importer.SetPropertyInteger(
		AI_CONFIG_PP_SBP_REMOVE,
		aiPrimitiveType_POINT | aiPrimitiveType_LINE);
	m_importer.SetPropertyInteger(AI_CONFIG_PP_FD_REMOVE, 1);
	// AssimpのCPU読み込みだけを作業スレッドへ移し、GPU生成とModel更新は呼び出し側で続けます。
	// futureの完了を待ってからImporterへ再び触れるため、Importerへの同時アクセスはありません。
	const auto readFile = [this, &_onProgress](const char* _path, unsigned int _flags) -> const aiScene*
	{
		if (!_onProgress)
		{
			return m_importer.ReadFile(_path, _flags);
		}
		auto result = std::async(std::launch::async,
			[this, filePath = std::string(_path), _flags]()
			{
				return m_importer.ReadFile(filePath, _flags);
			});
		while (result.wait_for(std::chrono::milliseconds(16)) != std::future_status::ready)
		{
			_onProgress();
		}
		return result.get();
	};

	// まずノード階層とスキン有無を壊さない条件で読み込みます。
	const unsigned int inspectionFlags =
		ModelImportFlags::BuildPostProcessFlags(_simpleMode, _flip, false);
	m_pScene = readFile(_file, inspectionFlags);
	if (m_pScene == nullptr)
	{
		Logger::Error(
			"[Model] Assimp load failed. Path = " + m_sourcePath
			+ ", Reason = " + m_importer.GetErrorString());
		return false;
	}

	const auto validateScene = [this]() -> bool
	{
		if (m_pScene == nullptr || m_pScene->mRootNode == nullptr)
		{
			Logger::Error("[Model] Assimp scene has no root node. Path = " + m_sourcePath);
			return false;
		}
		if (m_pScene->mNumMeshes == 0 || m_pScene->mMeshes == nullptr)
		{
			Logger::Error("[Model] Assimp scene has no meshes. Path = " + m_sourcePath);
			return false;
		}
		if (m_pScene->mNumMaterials > 0 && m_pScene->mMaterials == nullptr)
		{
			Logger::Error("[Model] Assimp scene has no material array. Path = " + m_sourcePath);
			return false;
		}
		if (m_pScene->mFlags & AI_SCENE_FLAGS_INCOMPLETE)
		{
			Logger::Warning("[Model] Assimp scene is marked incomplete. Path = " + m_sourcePath);
		}
		for (unsigned int meshIndex = 0; meshIndex < m_pScene->mNumMeshes; ++meshIndex)
		{
			const aiMesh* mesh = m_pScene->mMeshes[meshIndex];
			if (mesh == nullptr)
			{
				Logger::Error(
					"[Model] Assimp scene contains a null mesh. Path = " + m_sourcePath
					+ ", Mesh = " + std::to_string(meshIndex));
				return false;
			}
			if (mesh->mNumVertices > 0 && mesh->mVertices == nullptr)
			{
				Logger::Error(
					"[Model] Assimp mesh has no vertex array. Path = " + m_sourcePath
					+ ", Mesh = " + std::to_string(meshIndex));
				return false;
			}
			if (mesh->mNumFaces > 0 && mesh->mFaces == nullptr)
			{
				Logger::Error(
					"[Model] Assimp mesh has no face array. Path = " + m_sourcePath
					+ ", Mesh = " + std::to_string(meshIndex));
				return false;
			}
		}

		for (unsigned int materialIndex = 0;
			materialIndex < m_pScene->mNumMaterials; ++materialIndex)
		{
			if (m_pScene->mMaterials[materialIndex] == nullptr)
			{
				Logger::Error(
					"[Model] Assimp scene contains a null material. Path = "
					+ m_sourcePath + ", Material = " + std::to_string(materialIndex));
				return false;
			}
		}
		Logger::Info(
			"[Model] Assimp scene. Path = " + m_sourcePath
			+ ", Meshes = " + std::to_string(m_pScene->mNumMeshes)
			+ ", Materials = " + std::to_string(m_pScene->mNumMaterials)
			+ ", Animations = " + std::to_string(m_pScene->mNumAnimations));
		return true;
	};
	if (!validateScene())
	{
		return false;
	}
	
	bool hasMeshBones = false;
	for (unsigned int meshIndex = 0; meshIndex < m_pScene->mNumMeshes; ++meshIndex)
	{
		hasMeshBones = hasMeshBones || m_pScene->mMeshes[meshIndex]->mNumBones > 0;
	}
	if (!_simpleMode && _preTransformVertices && hasMeshBones)
	{
		Logger::Warning(
			"[Model] PreTransformVertices is ignored for skinned model. Path = "
			+ m_sourcePath);
	}
	else if (!_simpleMode && _preTransformVertices)
	{
		// 静的メッシュだけ、各ノードのローカル変換を頂点へベイクします。
		const unsigned int bakedFlags =
			ModelImportFlags::BuildPostProcessFlags(_simpleMode, _flip, true, hasMeshBones);
		m_pScene = readFile(_file, bakedFlags);
		if (m_pScene == nullptr)
		{
			Logger::Error(
				"[Model] Assimp baked load failed. Path = " + m_sourcePath
				+ ", Reason = " + m_importer.GetErrorString());
			return false;
		}
		if (!validateScene())
		{
			return false;
		}
		hasMeshBones = false;
		for (unsigned int meshIndex = 0; meshIndex < m_pScene->mNumMeshes; ++meshIndex)
		{
			hasMeshBones = hasMeshBones || m_pScene->mMeshes[meshIndex]->mNumBones > 0;
		}
	}

	// 最終的に採用したシーンをDFS順に並べ、親が必ず子より先になる共有スケルトンを作ります。
	BuildSkeleton(m_pScene->mRootNode, -1);
	m_globalInverse = ConvertMatrix(m_pScene->mRootNode->mTransformation).Invert();
	if (hasMeshBones && m_skeleton.size() > ModelSkinning::BONE_MAX)
	{
		Logger::Error(
			"[Model] Skeleton exceeds BONE_MAX. Path = " + m_sourcePath
			+ ", BoneCount = " + std::to_string(m_skeleton.size())
			+ ", Limit = " + std::to_string(ModelSkinning::BONE_MAX));
		m_meshes.clear();
		m_skeleton.clear();
		m_boneIndices.clear();
		return false;
	}

	// assimpメッシュから頂点・インデックスバッファを作成します。
	aiVector3D zero(0.0f, 0.0f, 0.0f);
	m_boundsMin = DirectX::XMFLOAT3(
		(std::numeric_limits<float>::max)(),
		(std::numeric_limits<float>::max)(),
		(std::numeric_limits<float>::max)());
	m_boundsMax = DirectX::XMFLOAT3(
		std::numeric_limits<float>::lowest(),
		std::numeric_limits<float>::lowest(),
		std::numeric_limits<float>::lowest());
	m_hasBounds = false;
	for (unsigned int i = 0; i < m_pScene->mNumMeshes; ++i)
	{
		Mesh mesh = {};
		const aiMesh* sourceMesh = m_pScene->mMeshes[i];
		Logger::Info(
			"[Model] Mesh. Path = " + m_sourcePath
			+ ", Mesh = " + std::to_string(i)
			+ ", Vertices = " + std::to_string(sourceMesh->mNumVertices)
			+ ", Faces = " + std::to_string(sourceMesh->mNumFaces)
			+ ", Bones = " + std::to_string(sourceMesh->mNumBones)
			+ ", Material = " + std::to_string(sourceMesh->mMaterialIndex));

		// 頂点属性を変換します。
		std::vector<Vertex> vtx;
		vtx.resize(sourceMesh->mNumVertices);
		for (unsigned int j = 0; j < vtx.size(); ++j)
		{
			// 欠けている属性には安全な既定値を使います。
			aiVector3D pos = sourceMesh->mVertices[j];
			aiVector3D uv = zero;
			if (sourceMesh->HasTextureCoords(0))
			{
				uv = sourceMesh->mTextureCoords[0][j];
			}
			aiVector3D normal = zero;
			if (sourceMesh->HasNormals())
			{
				normal = sourceMesh->mNormals[j];
			}
			// 頂点メモリ順はModel::Vertexの宣言順を維持します。
			aiVector3D tangent(1.0f, 0.0f, 0.0f);
			if (sourceMesh->HasTangentsAndBitangents())
			{
				tangent = sourceMesh->mTangents[j];
			}
			// バインドポーズのAABBを当たり判定の生成へ使えるよう記録します。
			m_boundsMin.x = (std::min)(m_boundsMin.x, pos.x);
			m_boundsMin.y = (std::min)(m_boundsMin.y, pos.y);
			m_boundsMin.z = (std::min)(m_boundsMin.z, pos.z);
			m_boundsMax.x = (std::max)(m_boundsMax.x, pos.x);
			m_boundsMax.y = (std::max)(m_boundsMax.y, pos.y);
			m_boundsMax.z = (std::max)(m_boundsMax.z, pos.z);
			m_hasBounds = true;
			vtx[j] = {
				DirectX::XMFLOAT3(pos.x, pos.y, pos.z),
				DirectX::XMFLOAT3(normal.x, normal.y, normal.z),
				DirectX::XMFLOAT2(uv.x, uv.y),
					DirectX::XMFLOAT3(tangent.x, tangent.y, tangent.z),
				{-1,-1,-1,-1},
				{0.0f,0.0f,0.0f,0.0f}
			};
		}

		// 各頂点へ最大4本のボーン番号とウェイトを割り当てます。
		for (unsigned int boneIndex = 0; boneIndex < sourceMesh->mNumBones; ++boneIndex)
		{
			const aiBone* sourceBone = sourceMesh->mBones[boneIndex];
			const auto foundBone = m_boneIndices.find(sourceBone->mName.C_Str());
			if (foundBone == m_boneIndices.end())
			{
				Logger::Warning(
					"[Model] Mesh bone is absent from the node hierarchy. Bone = "
					+ std::string(sourceBone->mName.C_Str()));
				continue;
			}

			SkeletonBone& bone = m_skeleton[foundBone->second];
			bone.m_offset = ConvertMatrix(sourceBone->mOffsetMatrix);
			bone.m_hasVertexWeight = sourceBone->mNumWeights > 0;
			for (unsigned int weightIndex = 0; weightIndex < sourceBone->mNumWeights; ++weightIndex)
			{
				const aiVertexWeight& sourceWeight = sourceBone->mWeights[weightIndex];
				if (sourceWeight.mVertexId >= vtx.size())
				{
					continue;
				}
				Vertex& vertex = vtx[sourceWeight.mVertexId];
				if (vertex.m_boneCount >= 4)
				{
					continue;
				}
				vertex.m_boneIndex[vertex.m_boneCount] = static_cast<int>(foundBone->second);
				vertex.m_boneWeight[vertex.m_boneCount] = sourceWeight.mWeight;
				++vertex.m_boneCount;
			}
		}

		// 数値誤差や切り捨て後もウェイト合計が1になるよう正規化します。
		for (Vertex& vertex : vtx)
		{
			float totalWeight = 0.0f;
			for (int weightIndex = 0; weightIndex < vertex.m_boneCount; ++weightIndex)
			{
				totalWeight += vertex.m_boneWeight[weightIndex];
			}
			if (totalWeight > std::numeric_limits<float>::epsilon())
			{
				for (int weightIndex = 0; weightIndex < vertex.m_boneCount; ++weightIndex)
				{
					vertex.m_boneWeight[weightIndex] /= totalWeight;
				}
			}
		}

		// 三角形面からインデックス列を作成します。
		std::vector<unsigned int> idx;
		idx.reserve(static_cast<std::size_t>(sourceMesh->mNumFaces) * 3);
		unsigned int skippedFaces = 0;
		unsigned int invalidFaces = 0;
		for (unsigned int faceIndex = 0; faceIndex < sourceMesh->mNumFaces; ++faceIndex)
		{
			const aiFace& face = sourceMesh->mFaces[faceIndex];
			if (face.mNumIndices != 3 || face.mIndices == nullptr)
			{
				++skippedFaces;
				Logger::Warning(
					"[Model] Non-triangle face skipped. Path = " + m_sourcePath
					+ ", Mesh = " + std::to_string(i)
					+ ", Face = " + std::to_string(faceIndex)
					+ ", Indices = " + std::to_string(face.mNumIndices));
				continue;
			}
			if (face.mIndices[0] >= sourceMesh->mNumVertices
				|| face.mIndices[1] >= sourceMesh->mNumVertices
				|| face.mIndices[2] >= sourceMesh->mNumVertices)
			{
				++invalidFaces;
				Logger::Warning(
					"[Model] Face index out of range. Path = " + m_sourcePath
					+ ", Mesh = " + std::to_string(i)
					+ ", Face = " + std::to_string(faceIndex));
				continue;
			}
			idx.insert(idx.end(), { face.mIndices[0], face.mIndices[1], face.mIndices[2] });
		}
		Logger::Info(
			"[Model] Mesh index conversion. Path = " + m_sourcePath
			+ ", Mesh = " + std::to_string(i)
			+ ", Triangles = " + std::to_string(idx.size() / 3)
			+ ", SkippedFaces = " + std::to_string(skippedFaces)
			+ ", InvalidFaces = " + std::to_string(invalidFaces));
		if (idx.empty())
		{
			Logger::Warning(
				"[Model] Mesh skipped because it has no drawable triangles. Path = "
				+ m_sourcePath + ", Mesh = " + std::to_string(i));
			continue;
		}

		// assimpのマテリアル番号を描画メッシュへ記録します。
		if (sourceMesh->mMaterialIndex >= m_pScene->mNumMaterials
			|| m_pScene->mMaterials == nullptr
			|| m_pScene->mMaterials[sourceMesh->mMaterialIndex] == nullptr)
		{
			Logger::Warning(
				"[Model] Mesh skipped because material index is invalid. Path = "
				+ m_sourcePath + ", Mesh = " + std::to_string(i)
				+ ", Material = " + std::to_string(sourceMesh->mMaterialIndex));
			continue;
		}
		mesh.m_materialID = sourceMesh->mMaterialIndex;

		// CPU配列から不変のGPUメッシュを作成します。
		MeshBuffer::Description desc = {};
		desc.m_pVtx = vtx.data();
		desc.m_vtxSize = sizeof(Vertex);
		desc.m_vtxCount = static_cast<UINT>(vtx.size());
		desc.m_pIdx = idx.data();
		desc.m_idxSize = sizeof(unsigned int);
		desc.m_idxCount = static_cast<UINT>(idx.size());
		desc.m_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		mesh.m_mesh = std::make_shared<MeshBuffer>(desc);
		if (!mesh.m_mesh || !mesh.m_mesh->IsValid())
		{
			HRESULT meshResult = E_FAIL;
			if (mesh.m_mesh)
			{
				meshResult = mesh.m_mesh->GetResult();
			}
			Logger::Error(
				"[Model] MeshBuffer creation failed. Path = " + m_sourcePath
				+ ", Mesh = " + std::to_string(i)
				+ ", HRESULT = "
				+ std::to_string(static_cast<long long>(meshResult)));
			m_meshes.clear();
			return false;
		}

		// 完成したメッシュをモデルへ追加します。
		for (const Vertex& vertex : vtx)
		{
			m_drawBounds.IncludeVertex(vertex.m_pos, vertex.m_boneIndex, vertex.m_boneWeight);
		}
		m_meshes.push_back(mesh);
	}
	if (m_meshes.empty())
	{
		Logger::Error("[Model] No drawable meshes remain after validation. Path = " + m_sourcePath);
		return false;
	}

	if (!m_hasBounds)
	{
		m_boundsMin = DirectX::XMFLOAT3(0.0f, 0.0f, 0.0f);
		m_boundsMax = DirectX::XMFLOAT3(0.0f, 0.0f, 0.0f);
	}

	// assimpマテリアルを描画用データへ変換します。
	aiColor3D color(0.0f, 0.0f, 0.0f);
	DirectX::XMFLOAT4 diffuse(1.0f, 1.0f, 1.0f, 1.0f);
	DirectX::XMFLOAT4 ambient(0.3f, 0.3f, 0.3f, 1.0f);
	for (unsigned int i = 0; i < m_pScene->mNumMaterials; ++i)
	{
		Material material = {};

		// diffuse・ambient・specularの既定値を補いながら取得します。
		float shininess;
		if (m_pScene->mMaterials[i]->Get(AI_MATKEY_COLOR_DIFFUSE, color) == AI_SUCCESS)
		{
			material.m_diffuse = DirectX::XMFLOAT4(color.r, color.g, color.b, 1.0f);
		}
		else
		{
			material.m_diffuse = diffuse;
		}
		if (m_pScene->mMaterials[i]->Get(AI_MATKEY_COLOR_AMBIENT, color) == AI_SUCCESS)
		{
			material.m_ambient = DirectX::XMFLOAT4(color.r, color.g, color.b, 1.0f);
		}
		else
		{
			material.m_ambient = ambient;
		}
		if (m_pScene->mMaterials[i]->Get(AI_MATKEY_SHININESS, shininess) != AI_SUCCESS)
		{
			shininess = 0.0f;
		}
		if (m_pScene->mMaterials[i]->Get(AI_MATKEY_COLOR_SPECULAR, color) == AI_SUCCESS)
		{
			material.m_specular = DirectX::XMFLOAT4(color.r, color.g, color.b, shininess);
		}
		else
		{
			material.m_specular = DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, shininess);
		}

		float opacity = 1.0f;
		if (m_pScene->mMaterials[i]->Get(AI_MATKEY_OPACITY, opacity) == AI_SUCCESS)
		{
			material.m_diffuse.w = opacity;
		}

		material.m_texture = LoadMaterialTexture(
			*m_pScene->mMaterials[i],
			aiTextureType_DIFFUSE,
			"Diffuse",
			_file,
			m_pScene);
		material.m_normalTexture = LoadMaterialTexture(
			*m_pScene->mMaterials[i],
			aiTextureType_NORMALS,
			"Normal",
			_file,
			m_pScene);
		if (!material.m_normalTexture)
		{
			material.m_normalTexture = LoadMaterialTexture(
				*m_pScene->mMaterials[i],
				aiTextureType_HEIGHT,
				"Height normal",
				_file,
				m_pScene);
		}

		// 解決結果をメッシュから参照できる順序で追加します。
		m_materials.push_back(material);
	}

	// モデル本体に含まれるクリップも共有アニメーションとして保持します。
	for (unsigned int animationIndex = 0; animationIndex < m_pScene->mNumAnimations; ++animationIndex)
	{
		const aiAnimation* animation = m_pScene->mAnimations[animationIndex];
		std::string clipName = animation->mName.C_Str();
		if (clipName.empty())
		{
			clipName = "Default";
			if (animationIndex != 0)
			{
				clipName += std::to_string(animationIndex);
			}
		}
		if (!HasMovingKeys(*animation))
		{
			Logger::Info("[Model] Static embedded animation skipped. Clip = " + clipName);
			continue;
		}
		BuildAnimationClip(*animation, clipName);
	}

	Logger::Info("[Model] Loaded. Path = " + m_sourcePath);
	failureReset.m_isCommitted = true;
	return true;
}

// 読み込みで生成・算出する状態を未読込の既定値へ戻す関数
void Model::ResetLoadedState()
{
	m_meshes.clear();
	m_materials.clear();
	m_skeleton.clear();
	m_boneIndices.clear();
	m_clips.clear();
	m_animationSources.clear();
	m_clipOrder.clear();
	m_globalInverse = SimpleMath::Matrix();
	m_boundsMin = {};
	m_boundsMax = {};
	m_hasBounds = false;
	m_drawBounds = {};
}

// GPUリソースを作らず、スケルトンと埋め込みアニメーションだけを読み込む関数
bool Model::LoadAnimationOnly(const char* _file, bool _flip)
{
	if (_file == nullptr || *_file == '\0')
	{
		Logger::Error("[Model] Animation-only model path is empty.");
		return false;
	}

	ResetLoadedState();
	m_sourcePath = _file;
	m_scaleBase = 1.0f;
	m_importer.SetPropertyInteger(AI_CONFIG_IMPORT_FBX_PRESERVE_PIVOTS, 0);
	m_importer.SetPropertyInteger(
		AI_CONFIG_PP_SBP_REMOVE,
		aiPrimitiveType_POINT | aiPrimitiveType_LINE);
	m_importer.SetPropertyInteger(AI_CONFIG_PP_FD_REMOVE, 1);
	m_pScene = m_importer.ReadFile(
		_file,
		ModelImportFlags::BuildPostProcessFlags(false, _flip, false));
	if (m_pScene == nullptr || m_pScene->mRootNode == nullptr)
	{
		Logger::Error(
			"[Model] Animation-only model load failed. Path = " + m_sourcePath
			+ ", Reason = " + m_importer.GetErrorString());
		return false;
	}

	BuildSkeleton(m_pScene->mRootNode, -1);
	m_globalInverse = ConvertMatrix(m_pScene->mRootNode->mTransformation).Invert();
	if (m_skeleton.size() > ModelSkinning::BONE_MAX)
	{
		Logger::Error(
			"[Model] Animation-only skeleton exceeds BONE_MAX. Path = " + m_sourcePath
			+ ", BoneCount = " + std::to_string(m_skeleton.size())
			+ ", Limit = " + std::to_string(ModelSkinning::BONE_MAX));
		m_skeleton.clear();
		m_boneIndices.clear();
		return false;
	}

	// GPU生成を省いても、実行時と同じオフセット行列とウェイト対象ボーンを保持します。
	for (unsigned int meshIndex = 0; meshIndex < m_pScene->mNumMeshes; ++meshIndex)
	{
		const aiMesh* sourceMesh = m_pScene->mMeshes[meshIndex];
		if (sourceMesh == nullptr)
		{
			Logger::Error(
				"[Model] Animation-only scene contains a null mesh. Path = " + m_sourcePath
				+ ", Mesh = " + std::to_string(meshIndex));
			return false;
		}
		for (unsigned int boneIndex = 0; boneIndex < sourceMesh->mNumBones; ++boneIndex)
		{
			const aiBone* sourceBone = sourceMesh->mBones[boneIndex];
			if (sourceBone == nullptr)
			{
				Logger::Error(
					"[Model] Animation-only mesh contains a null bone. Path = " + m_sourcePath
					+ ", Mesh = " + std::to_string(meshIndex)
					+ ", Bone = " + std::to_string(boneIndex));
				return false;
			}
			const auto foundBone = m_boneIndices.find(sourceBone->mName.C_Str());
			if (foundBone == m_boneIndices.end())
			{
				Logger::Warning(
					"[Model] Animation-only mesh bone is absent from the node hierarchy. Bone = "
					+ std::string(sourceBone->mName.C_Str()));
				continue;
			}
			SkeletonBone& bone = m_skeleton[foundBone->second];
			bone.m_offset = ConvertMatrix(sourceBone->mOffsetMatrix);
			bone.m_hasVertexWeight = sourceBone->mNumWeights > 0;
		}
	}
	for (unsigned int animationIndex = 0; animationIndex < m_pScene->mNumAnimations; ++animationIndex)
	{
		const aiAnimation* animation = m_pScene->mAnimations[animationIndex];
		if (animation == nullptr || !HasMovingKeys(*animation))
		{
			continue;
		}
		std::string clipName = animation->mName.C_Str();
		if (clipName.empty())
		{
			clipName = "Default";
			if (animationIndex != 0)
			{
				clipName += std::to_string(animationIndex);
			}
		}
		BuildAnimationClip(*animation, clipName);
	}

	return !m_skeleton.empty();
}
// 外部FBXのアニメーションを対象スケルトンへ変換して登録する関数
bool Model::LoadAnimation(
	const char* _fileName,
	const char* _name,
	bool _flip,
	bool _replaceExisting)
{
	if (_fileName == nullptr || *_fileName == '\0' || _name == nullptr || *_name == '\0')
	{
		Logger::Error("[Model] Animation path or clip name is empty.");
		return false;
	}

	int flag = 0;
	if (_flip)
	{
		flag |= aiProcess_ConvertToLeftHanded;
	}

	Assimp::Importer animationImporter;
	// Model::Load と同じノード階層になるよう、$AssimpFbx$補助ノードを作らせません。
	// これでアニメチャンネルのノード名が共有スケルトンのボーン名と一致します。
	animationImporter.SetPropertyInteger(AI_CONFIG_IMPORT_FBX_PRESERVE_PIVOTS, 0);
	// 外部クリップではスケルトン階層とアニメーションだけが必要です。
	animationImporter.SetPropertyInteger(AI_CONFIG_IMPORT_FBX_READ_MATERIALS, 0);
	animationImporter.SetPropertyInteger(AI_CONFIG_IMPORT_FBX_READ_TEXTURES, 0);
	animationImporter.SetPropertyInteger(AI_CONFIG_IMPORT_FBX_READ_CAMERAS, 0);
	animationImporter.SetPropertyInteger(AI_CONFIG_IMPORT_FBX_READ_LIGHTS, 0);
	animationImporter.SetPropertyInteger(AI_CONFIG_IMPORT_FBX_READ_WEIGHTS, 0);
	animationImporter.SetPropertyInteger(
		AI_CONFIG_PP_SBP_REMOVE,
		aiPrimitiveType_POINT | aiPrimitiveType_LINE);
	animationImporter.SetPropertyInteger(AI_CONFIG_PP_FD_REMOVE, 1);
	const aiScene* animationScene = animationImporter.ReadFile(_fileName, flag);
	if (animationScene == nullptr || !animationScene->HasAnimations())
	{
		Logger::Error(
			"[Model] Animation load failed. Path = " + std::string(_fileName)
			+ ", Reason = " + animationImporter.GetErrorString());
		return false;
	}

	const bool replacing = _replaceExisting && m_clips.contains(_name);
	if (!BuildAnimationClip(
		*animationScene->mAnimations[0],
		_name,
		_replaceExisting,
		animationScene->mRootNode,
		true))
	{
		return false;
	}
	std::string registeredName;
	if (replacing)
	{
		registeredName = _name;
	}
	else
	{
		registeredName = m_clipOrder.back();
	}
	m_animationSources[registeredName] = { std::filesystem::path(_fileName).lexically_normal().string(), _flip };

	Logger::Info(
		"[Model] Animation loaded. Path = " + std::string(_fileName)
		+ ", Clip = " + _name);
	return true;
}

// 同じ入力元の共有クリップを再利用する関数
bool Model::EnsureAnimationLoaded(const char* _fileName, const char* _name, bool _flip)
{
	if (IsAnimationLoadedFrom(_fileName, _name, _flip))
	{
		return true;
	}
	return LoadAnimation(_fileName, _name, _flip, true);
}

// 共有クリップの入力元を確認する関数
bool Model::IsAnimationLoadedFrom(const char* _fileName, const char* _name, bool _flip) const
{
	if (_fileName == nullptr || *_fileName == '\0' || _name == nullptr || *_name == '\0'
		|| !m_clips.contains(_name))
	{
		return false;
	}
	const auto found = m_animationSources.find(_name);
	return found != m_animationSources.end()
		&& found->second.m_flip == _flip
		&& found->second.m_path == std::filesystem::path(_fileName).lexically_normal().string();
}

void Model::Draw(int _texSlot, unsigned int _materialCBSlot, bool _bindShaders)
{
	if (m_pVS == nullptr || m_pPS == nullptr)
	{
		Logger::Warning("[Model] Draw skipped because shaders are not set. Path = " + m_sourcePath);
		return;
	}
	// モデル切り替え時に前モデルのSRVを一瞬でも使わないよう、現モデルの描画前に解除します。
	// SetTextureは呼び出し時にD3D11へ反映されるため、次のメッシュで現在のマテリアルを設定できます。
	if (_texSlot >= 0)
	{
		m_pPS->SetTexture(static_cast<UINT>(_texSlot), nullptr);
	}
	m_pPS->SetTexture(1, nullptr);

	if (_bindShaders)
	{
		m_pVS->Bind();
		m_pPS->Bind();
	}
	for (const Mesh& mesh : m_meshes)
	{
		if (!mesh.m_mesh || mesh.m_materialID >= m_materials.size())
		{
			continue;
		}
		const Material& material = m_materials[mesh.m_materialID];
		CBMaterial materialBuffer{};
		materialBuffer.m_diffuse = material.m_diffuse;
		materialBuffer.m_ambient = material.m_ambient;
		if (material.m_texture)
		{
			materialBuffer.m_flags.x = 1.0f;
		}
		if (material.m_normalTexture)
		{
			materialBuffer.m_flags.y = 1.0f;
		}
		m_pPS->WriteBuffer(_materialCBSlot, &materialBuffer);
		if (_texSlot >= 0)
		{
			m_pPS->SetTexture(static_cast<UINT>(_texSlot), material.m_texture.get());
		}
		m_pPS->SetTexture(1, material.m_normalTexture.get());
		mesh.m_mesh->Draw();
	}
}

// 深度専用頂点シェーダーでモデルを描画する関数
// バインドポーズAABBの下限を取得する関数
const DirectX::XMFLOAT3& Model::GetBoundsMin() const
{
	return m_boundsMin;
}

// バインドポーズAABBの上限を取得する関数
const DirectX::XMFLOAT3& Model::GetBoundsMax() const
{
	return m_boundsMax;
}

// バインドポーズAABBを取得済みか確認する関数
bool Model::HasBounds() const
{
	return m_hasBounds;
}

// 読み込み時に集計した頂点範囲を、実際の描画行列と現在姿勢で変換します。
bool Model::TryGetWorldDrawBounds(const DirectX::XMMATRIX& _world,
    std::span<const SimpleMath::Matrix> _palette, DirectX::BoundingBox& _out) const
{
    return !m_meshes.empty() && m_drawBounds.TryGetWorldBounds(_world, _palette, _out);
}

// 現在の描画境界の内部点だけを、全ボーンの境界計算をせず取得します。
bool Model::TryGetDrawBoundsProbe(const DirectX::XMMATRIX& _world,
    std::span<const SimpleMath::Matrix> _palette, DirectX::XMFLOAT3& _out) const
{
    return !m_meshes.empty() && m_drawBounds.TryGetWorldProbe(_world, _palette, _out);
}

void Model::DrawShadowDepth(VertexShader* _vertexShader, bool _bindShader)
{
	if (_vertexShader == nullptr)
	{
		return;
	}

	if (_bindShader)
	{
		_vertexShader->Bind();
	}
	PixelShader::Unbind();
	for (const Mesh& mesh : m_meshes)
	{
		if (mesh.m_mesh != nullptr)
		{
			mesh.m_mesh->Draw();
		}
	}
}

// assimpノードをDFS順で共有スケルトンへ追加する関数
void Model::BuildSkeleton(const aiNode* _node, int _parentIndex)
{
	if (_node == nullptr)
	{
		return;
	}

	SkeletonBone bone;
	bone.m_name = _node->mName.C_Str();
	bone.m_parentIndex = _parentIndex;
	bone.m_bindLocal = ConvertMatrix(_node->mTransformation);
	const int currentIndex = static_cast<int>(m_skeleton.size());
	m_boneIndices[bone.m_name] = static_cast<std::size_t>(currentIndex);
	m_skeleton.push_back(std::move(bone));

	for (unsigned int childIndex = 0; childIndex < _node->mNumChildren; ++childIndex)
	{
		BuildSkeleton(_node->mChildren[childIndex], currentIndex);
	}
}

// assimpアニメーションを秒単位の共有クリップへ変換する関数
bool Model::BuildAnimationClip(
	const aiAnimation& _animation,
	const std::string& _name,
	bool _replaceExisting,
	const aiNode* _sourceRoot,
	bool _retargetExternal)
{
	if (_name.empty() || m_skeleton.empty())
	{
		return false;
	}

	// ファイルに再生レートがない場合は既定値で秒へ換算します。
	double ticksPerSecond = ModelSkinning::DEFAULT_TICKS_PER_SECOND;
	if (_animation.mTicksPerSecond > 0.0)
	{
		ticksPerSecond = _animation.mTicksPerSecond;
	}
	const bool isReplacing = _replaceExisting && m_clips.contains(_name);
	std::string registeredName = _name;
	for (std::size_t suffix = 2; !isReplacing && m_clips.contains(registeredName); ++suffix)
	{
		registeredName = _name + "_" + std::to_string(suffix);
	}
	AnimationClip clip;
	clip.m_name = registeredName;
	clip.m_durationSeconds = _animation.mDuration / ticksPerSecond;
	clip.m_channels.resize(m_skeleton.size());
	bool applyRetarget = _retargetExternal;
	if (applyRetarget && _sourceRoot != nullptr)
	{
		applyRetarget = false;
		for (unsigned int channelIndex = 0; channelIndex < _animation.mNumChannels; ++channelIndex)
		{
			const aiNodeAnim* sourceChannel = _animation.mChannels[channelIndex];
			if (sourceChannel == nullptr)
			{
				continue;
			}
			const auto targetBone = m_boneIndices.find(sourceChannel->mNodeName.C_Str());
			if (targetBone == m_boneIndices.end())
			{
				continue;
			}
			const aiNode* sourceNode = FindNodeByName(_sourceRoot, sourceChannel->mNodeName.C_Str());
			if (sourceNode == nullptr || !IsNearlySameMatrix(
				m_skeleton[targetBone->second].m_bindLocal,
				ConvertMatrix(sourceNode->mTransformation)))
			{
				applyRetarget = true;
				break;
			}
		}
	}

	for (unsigned int channelIndex = 0; channelIndex < _animation.mNumChannels; ++channelIndex)
	{
		const aiNodeAnim* sourceChannel = _animation.mChannels[channelIndex];
		if (sourceChannel == nullptr)
		{
			continue;
		}
		const auto foundBone = m_boneIndices.find(sourceChannel->mNodeName.C_Str());
		if (foundBone == m_boneIndices.end())
		{
			continue;
		}

		AnimationChannel& channel = clip.m_channels[foundBone->second];
		const bool isExternalHips = _retargetExternal
			&& std::string_view(sourceChannel->mNodeName.C_Str()) == "mixamorig:Hips";
		DirectX::SimpleMath::Vector3 targetBindScale;
		DirectX::SimpleMath::Quaternion targetBindRotation;
		DirectX::SimpleMath::Vector3 targetBindTranslation;
		if (!TryDecompose(
			m_skeleton[foundBone->second].m_bindLocal,
			targetBindScale,
			targetBindRotation,
			targetBindTranslation))
		{
			Logger::Error(
				"[Model] Target bind transform cannot be decomposed. Clip = " + _name
				+ ", Bone = " + sourceChannel->mNodeName.C_Str());
			return false;
		}

		DirectX::SimpleMath::Vector3 sourceBindScale;
		DirectX::SimpleMath::Quaternion sourceBindRotation;
		DirectX::SimpleMath::Vector3 sourceBindTranslation;
		if (applyRetarget || isExternalHips)
		{
			const aiNode* sourceNode = FindNodeByName(_sourceRoot, sourceChannel->mNodeName.C_Str());
			bool isSourceBindAvailable = false;
			if (sourceNode != nullptr)
			{
				isSourceBindAvailable = TryDecompose(
				ConvertMatrix(sourceNode->mTransformation),
				sourceBindScale,
				sourceBindRotation,
				sourceBindTranslation);
			}
			if (!isSourceBindAvailable)
			{
				Logger::Error(
					"[Model] External animation source bind transform is unavailable. Clip = " + _name
					+ ", Bone = " + sourceChannel->mNodeName.C_Str());
				return false;
			}
		}

		channel.m_positions.reserve(sourceChannel->mNumPositionKeys);
		for (unsigned int keyIndex = 0; keyIndex < sourceChannel->mNumPositionKeys; ++keyIndex)
		{
			const aiVectorKey& key = sourceChannel->mPositionKeys[keyIndex];
			DirectX::XMFLOAT3 position{ key.mValue.x, key.mValue.y, key.mValue.z };
			if (isExternalHips)
			{
				position = { targetBindTranslation.x, targetBindTranslation.y, targetBindTranslation.z };
				// ゲーム側の移動と二重にならないよう水平移動を除き、踏み込み等の上下動だけ残します。
				position.y += key.mValue.y - sourceBindTranslation.y;
			}
			else if (applyRetarget)
			{
				position = { targetBindTranslation.x, targetBindTranslation.y, targetBindTranslation.z };
			}
			channel.m_positions.push_back({
				key.mTime / ticksPerSecond,
				position });
		}

		channel.m_rotations.reserve(sourceChannel->mNumRotationKeys);
		for (unsigned int keyIndex = 0; keyIndex < sourceChannel->mNumRotationKeys; ++keyIndex)
		{
			const aiQuatKey& key = sourceChannel->mRotationKeys[keyIndex];
			DirectX::SimpleMath::Quaternion rotation{
				key.mValue.x, key.mValue.y, key.mValue.z, key.mValue.w };
			if (applyRetarget)
			{
				rotation = RetargetRotation(sourceBindRotation, rotation, targetBindRotation);
			}
			channel.m_rotations.push_back({
				key.mTime / ticksPerSecond,
				{ rotation.x, rotation.y, rotation.z, rotation.w } });
		}

		channel.m_scales.reserve(sourceChannel->mNumScalingKeys);
		for (unsigned int keyIndex = 0; keyIndex < sourceChannel->mNumScalingKeys; ++keyIndex)
		{
			const aiVectorKey& key = sourceChannel->mScalingKeys[keyIndex];
			DirectX::XMFLOAT3 scale;
			if (applyRetarget)
			{
				scale = DirectX::XMFLOAT3{ targetBindScale.x, targetBindScale.y, targetBindScale.z };
			}
			else
			{
				scale = DirectX::XMFLOAT3{ key.mValue.x, key.mValue.y, key.mValue.z };
			}
			channel.m_scales.push_back({
				key.mTime / ticksPerSecond,
				scale });
		}
	}

	if (!isReplacing)
	{
		m_clipOrder.push_back(registeredName);
	}
	m_clips[registeredName] = std::move(clip);
	m_animationSources.erase(registeredName);
	return true;
}

// 頂点ウェイトを持つモデルか確認する関数
bool Model::HasSkin() const
{
	return std::any_of(
		m_skeleton.begin(), m_skeleton.end(),
		[](const SkeletonBone& _bone)
		{
			return _bone.m_hasVertexWeight;
		});
}

// 共有スケルトンを取得する関数
const std::vector<Model::SkeletonBone>& Model::GetSkeleton() const
{
	return m_skeleton;
}

// ボーン名から共有スケルトン上の添字を引く関数
int Model::FindBoneIndex(const std::string& _name) const
{
	const auto found = m_boneIndices.find(_name);
	if (found == m_boneIndices.end())
	{
		return -1;
	}
	return static_cast<int>(found->second);
}

// 共有クリップを名前で取得する関数
const Model::AnimationClip* Model::FindClip(const std::string& _name) const
{
	const auto found = m_clips.find(_name);
	if (found == m_clips.end())
	{
		return nullptr;
	}
	return &found->second;
}

// 登録順のクリップ名一覧を取得する関数
const std::vector<std::string>& Model::GetClipNames() const
{
	return m_clipOrder;
}

// 指定クリップの有効チャンネル数を取得する関数
std::size_t Model::GetClipChannelCount(const std::string& _name) const
{
	const AnimationClip* clip = FindClip(_name);
	if (clip == nullptr)
	{
		return 0;
	}
	return static_cast<std::size_t>(std::count_if(
		clip->m_channels.begin(), clip->m_channels.end(), HasKeys));
}

// 指定クリップの可動チャンネル数を取得する関数
std::size_t Model::GetClipMovingChannelCount(const std::string& _name) const
{
	const AnimationClip* clip = FindClip(_name);
	if (clip == nullptr)
	{
		return 0;
	}
	return static_cast<std::size_t>(std::count_if(
		clip->m_channels.begin(), clip->m_channels.end(), IsMoving));
}

// ルート変換の逆行列を取得する関数
const DirectX::SimpleMath::Matrix& Model::GetGlobalInverse() const
{
	return m_globalInverse;
}

// モデル読み込み時の基準倍率を取得する関数
float Model::GetScaleBase() const
{
	return m_scaleBase;
}

// assimp行列をSimpleMath行列へ変換する関数
DirectX::SimpleMath::Matrix Model::ConvertMatrix(const aiMatrix4x4& _matrix)
{
	return {
		_matrix.a1, _matrix.b1, _matrix.c1, _matrix.d1,
		_matrix.a2, _matrix.b2, _matrix.c2, _matrix.d2,
		_matrix.a3, _matrix.b3, _matrix.c3, _matrix.d3,
		_matrix.a4, _matrix.b4, _matrix.c4, _matrix.d4
	};
}
