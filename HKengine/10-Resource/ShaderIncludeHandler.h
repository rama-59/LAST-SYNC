#pragma once

#include <d3dcompiler.h>

#include <filesystem>

/**
 * @brief Data/Shaders配下だけを探索するHLSLインクルード解決器です。
 */
class ShaderIncludeHandler final : public ID3DInclude
{
public:
    /**
     * @brief シェーダーのルートディレクトリを指定して生成します。
     * @param[in] _shaderDirectory インクルード探索のルートです。
     */
    explicit ShaderIncludeHandler(std::filesystem::path _shaderDirectory);

    /**
     * @brief HLSLインクルードファイルを開きます。
     * @param[in] _includeType インクルード種別です。
     * @param[in] _fileName インクルードする相対ファイル名です。
     * @param[in] _parentData 親ソースのデータです。
     * @param[out] _data 読み込んだデータのアドレスです。
     * @param[out] _bytes 読み込んだバイト数です。
     * @return 読み込み結果を示すHRESULTです。
     */
    HRESULT Open(
        D3D_INCLUDE_TYPE _includeType,
        LPCSTR _fileName,
        LPCVOID _parentData,
        LPCVOID* _data,
        UINT* _bytes) override;

    /**
     * @brief Openで確保したインクルードデータを解放します。
     * @param[in] _data Openで返したデータです。
     * @return 常にS_OKを返します。
     */
    HRESULT Close(LPCVOID _data) override;

private:
    std::filesystem::path m_shaderDirectory;
};

