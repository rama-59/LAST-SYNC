// IPv4 IGD へ直接問い合わせるポートマッパーを定義します。
#pragma once

#include "IPortMapper.h"

#include <memory>
#include <string_view>
#include <utility>
#include <vector>

/** @brief SSDP と HTTP/SOAP を用いる IPortMapper 実装です。 */
class UpnpPortMapper final : public IPortMapper
{
public:
    /**
     * @brief 接続状態を初期化します。
     * @details 内部状態を作り、WSAStartup の成功を記録します。
     */
    UpnpPortMapper();
    /**
     * @brief 接続状態を解放します。
     * @details このインスタンスで Winsock を初期化できた場合だけ WSACleanup を呼びます。
     */
    ~UpnpPortMapper() override;
    /**
     * @brief 既存 UDP マッピングを照会します。
     * @details SOAP結果を未登録・利用不可・失敗に振り分け、成功時は項目を検証して entry に格納します。
     * @param[in] _externalPort 外側ポートです。
     * @param[out] _entry 取得結果です。
     * @return 照会結果です。
     */
    PORT_MAPPING_LOOKUP_RESULT FindExisting(std::uint16_t _externalPort, PortMappingEntry& _entry) override;
    /**
     * @brief UDP マッピングを追加します。
     * @details UDP設定と経路選択IPv4への一致を確認し、AddPortMapping の成功を返します。
     * @param[in] _entry 追加内容です。
     * @return 成功なら true です。
     */
    bool Add(const PortMappingEntry& _entry) override;
    /**
     * @brief UDP マッピングを削除します。
     * @details 対象の外側UDPポートで削除要求を作り、SOAP操作の成功を返します。
     * @param[in] _externalPort 外側ポートです。
     * @return 成功なら true です。
     */
    bool Remove(std::uint16_t _externalPort) override;
    /**
     * @brief IGD の外側 IPv4 を取得します。
     * @details 外側アドレスを照会して数値IPv4を検証し、不正な応答はエラーを記録して nullopt にします。
     * @return 有効な IPv4 です。
     */
    std::optional<std::string> GetExternalIPv4() override;
    /**
     * @brief 最後のエラーを返します。
     * @details 内部状態に保存した直近のエラー文字列をコピーして返します。
     * @return エラー詳細です。
     */
    std::string GetLastError() const override;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

/** @brief ルーターへ接続せずに検証できる IGD プロトコル処理です。 */
namespace UpnpProtocol
{
    struct HttpResponse { unsigned m_status = 0; std::string m_body; };
    struct Service { std::string m_type; std::string m_controlUrl; };
    enum class RESULT
    {
        SUCCESS,
        NOT_FOUND,
        ERROR_VALUE,
    };

    /**
     * @brief 安全な同一ゲートウェイ HTTP URL か確認します。
     * @details URLを検証・分解し、抽出した数値IPv4が許可したゲートウェイと一致するか返します。
     * @param[in] _url 対象 URL です。
     * @param[in] _gateway ゲートウェイ IPv4 です。
     * @return 安全なら true です。
     */
    bool IsGatewayUrl(std::string_view _url, std::string_view _gateway);
    /**
     * @brief 機器記述の WAN サービスを列挙します。
     * @details 記述URL・名前空間・URLBaseを検証し、同一ゲートウェイ内のWAN制御サービスを列挙します。
     * @param[in] _xml 記述 XML です。
     * @param[in] _descriptionUrl 記述 URL です。
     * @param[in] _gateway ゲートウェイです。
     * @param[out] _services 利用可能なサービスです。
     * @param[out] _error エラーです。
     * @return 有効な候補があれば true です。
     */
    bool ParseDescription(std::string_view _xml, std::string_view _descriptionUrl, std::string_view _gateway, std::vector<Service>& _services, std::string& _error);
    /**
     * @brief SOAP 要求 XML を作ります。
     * @details SOAP Envelope と操作要素を作り、引数の値をXMLエスケープして追加します。
     * @param[in] _action 操作名です。
     * @param[in] _serviceType サービス種別です。
     * @param[in] _arguments 引数名と値です。
     * @return XML です。
     */
    std::string BuildRequest(std::string_view _action, std::string_view _serviceType, const std::vector<std::pair<std::string, std::string>>& _arguments);
    /**
     * @brief 既存 UDP マッピング照会の引数を作ります。
     * @details 照会対象ポートを文字列化し、RemoteHost は空、Protocol は UDP に設定します。
     * @param[in] _externalPort 外側ポートです。
     * @return SOAP 引数です。
     */
    std::vector<std::pair<std::string, std::string>> FindArguments(std::uint16_t _externalPort);
    /**
     * @brief UDP マッピング追加の引数を作ります。
     * @details 内外ポート・転送先・有効状態・説明文を並べ、リース時間を0に設定します。
     * @param[in] _entry 追加内容です。
     * @return SOAP 引数です。
     */
    std::vector<std::pair<std::string, std::string>> AddArguments(const PortMappingEntry& _entry);
    /**
     * @brief UDP マッピング削除の引数を作ります。
     * @details FindArguments と同じポート・RemoteHost・UDP指定を削除要求にも使います。
     * @param[in] _externalPort 外側ポートです。
     * @return SOAP 引数です。
     */
    std::vector<std::pair<std::string, std::string>> DeleteArguments(std::uint16_t _externalPort);
    /**
     * @brief SOAP 応答の形と fault を確認します。
     * @details HTTP状態とSOAP構造を検証し、成功値を抽出します。既存照会の正式な714 faultだけを未登録として扱います。
     * @param[in] _response HTTP 応答です。
     * @param[in] _action 操作名です。
     * @param[in] _serviceType サービス種別です。
     * @param[out] _values 結果の子要素です。
     * @param[out] _error エラーです。
     * @return 判定です。
     */
    RESULT ParseResponse(const HttpResponse& _response, std::string_view _action, std::string_view _serviceType, std::vector<std::pair<std::string, std::string>>& _values, std::string& _error);
    /**
     * @brief 既存マッピングの値を検証します。
     * @details 内部ポート・IPv4・有効フラグ・説明文を検証し、UDPの照会結果として entry に格納します。
     * @param[in] _values SOAP 結果です。
     * @param[in] _externalPort 照会ポートです。
     * @param[out] _entry 取得結果です。
     * @return 有効なら true です。
     */
    bool ParseMapping(const std::vector<std::pair<std::string, std::string>>& _values, std::uint16_t _externalPort, PortMappingEntry& _entry);
    /**
     * @brief 外側 IPv4 を検証します。
     * @details 重複しない NewExternalIPAddress を取り出し、数値IPv4として解析できる場合だけ返します。
     * @param[in] _values SOAP 結果です。
     * @return 有効な IPv4 です。
     */
    std::optional<std::string> ParseExternalAddress(const std::vector<std::pair<std::string, std::string>>& _values);
}
