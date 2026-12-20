#pragma once

#include <filesystem>
#include <memory>
#include <string>

class Shader;

/**
 * @brief 実行時HLSLコンパイル対象のシェーダーステージです。
 */
enum class SHADER_STAGE
{
    VERTEX,
    PIXEL,
};

/**
 * @brief Data/ShadersのHLSLを読み込み、コンパイル済みシェーダーをキャッシュします。
 */
namespace ShaderLibrary
{
    /**
     * @brief シェーダー名からData/Shaders配下のファイルパスを組み立てます。
     * @param[in] _shaderName 拡張子を除くシェーダー名、または.hlsl付きの名前です。
     * @return 解決前のData/Shadersパスです。不正な名前なら空パスです。
     */
    std::filesystem::path BuildShaderPath(const std::string& _shaderName);

    /**
     * @brief Data/Shaders配下のインクルードパスを解決します。
     * @param[in] _includeName シェーダーから指定された相対パスです。
     * @return 解決前のData/Shadersパスです。ルート外なら空パスです。
     */
    std::filesystem::path ResolveIncludePath(const std::string& _includeName);

    /**
     * @brief HLSLファイルを指定ステージで読み込み、キャッシュします。
     * @param[in] _shaderName Data/Shaders配下のシェーダー名です。
     * @param[in] _stage コンパイルするシェーダーステージです。
     * @return 成功時はシェーダー、失敗時はnullptrです。
     */
    std::shared_ptr<Shader> Load(const std::string& _shaderName, SHADER_STAGE _stage);

    /**
     * @brief キャッシュ済みシェーダーをすべて再コンパイルします。
     * @return すべて成功した場合はtrueです。
     */
    bool ReloadAll();

    /**
     * @brief 直前の読み込み・コンパイルエラーを取得します。
     * @return エラー文字列です。
     */
    const std::string& GetLastError();

    /**
     * @brief シェーダーキャッシュを破棄します。
     */
    void Clear();
}

