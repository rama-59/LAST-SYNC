#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

class Model;

/** @brief 不変のModel GPUリソースを弱参照で共有します。 */
namespace ModelCache
{
    /** @brief モデル読み込み結果を区別するパラメーターです。 */
    struct LoadParams
    {
        float m_scaleBase = 1.0f;
        bool m_flipToLeftHanded = true;
        bool m_simple = false;
        bool m_preTransformVertices = false;
    };

    namespace detail
    {
        /**
         * @brief モデルパスと読み込み条件からキャッシュキーを作成します。
         * @param[in] _filePath 解決済みモデルパスです。
         * @param[in] _params モデル読み込み条件です。
         * @return 同一条件を一意に表すキャッシュキーです。
         */
        std::string MakeKey(const std::filesystem::path& _filePath, const LoadParams& _params);
    }

    /**
     * @brief 解決済みパスと読み込み条件に一致するModelを取得します。
     * @param[in] _filePath 解決済みモデルパスです。
     * @param[in] _params モデル読み込み条件です。
     * @param[in] _onProgress CPU読み込み中に呼び出し側スレッドで実行する進捗処理です。
     * @return 読み込み済みModel、失敗時はnullptrです。
     */
    std::shared_ptr<Model> GetOrLoad(
        const std::filesystem::path& _filePath,
        const LoadParams& _params,
        std::function<void()> _onProgress = {});

    /**
     * @brief 指定モデルの弱参照を外し、次の読み込みで保存済みデータを復元します。既存の利用者は保持します。
     * @param[in] _filePath 解決済みモデルパスです。
     * @param[in] _params 無効化する読み込み条件です。
     */
    void Invalidate(const std::filesystem::path& _filePath, const LoadParams& _params);

    /** @brief キャッシュが保持する弱参照をすべて破棄します。 */
    void Clear();
}
