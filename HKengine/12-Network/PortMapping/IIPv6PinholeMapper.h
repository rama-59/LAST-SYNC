#pragma once

#include <cstdint>
#include <optional>
#include <string>

enum class IPV6_PINHOLE_AVAILABILITY : std::uint8_t
{
    READY,
    NOT_FOUND,
    UNSUPPORTED,
    FIREWALL_DISABLED,
    NOT_ALLOWED,
    FAILED
};

struct IPv6PinholeRequest
{
    std::string m_internalAddress;
    std::uint16_t m_internalPort = 0;
    std::uint32_t m_leaseSeconds = 120;
};

/** @brief ワーカースレッド内で IPv6 ファイアウォールのピンホールを操作する契約です。 */
class IIPv6PinholeMapper
{
public:
    /** @brief 実装を破棄します。 */
    // 基底型から派生マッパーの解放処理を呼べるよう、既定の仮想デストラクターを使います。
    virtual ~IIPv6PinholeMapper() = default;
    /**
     * @brief ゲートウェイと IPv6 ファイアウォール制御を探索します。
     * @details 実装先でルーターと制御サービスを探し、ファイアウォール設定に基づく利用可否を返します。
     * @return 利用可能状態です。
     */
    virtual IPV6_PINHOLE_AVAILABILITY Discover() = 0;
    /**
     * @brief UDP ピンホールを追加します。
     * @details 指定IPv6・UDPポート・有効期間の受信許可を実装先へ要求し、成功時に管理用IDを返します。
     * @param[in] _request ローカル IPv6 とポート、期限です。
     * @return 成功時の識別子です。
     */
    virtual std::optional<std::uint16_t> Add(const IPv6PinholeRequest& _request) = 0;
    /**
     * @brief ピンホールの期限を更新します。
     * @details 作成済みIDと新しい有効期間を実装先へ渡し、許可の期限を延長できたかを返します。
     * @param[in] _id 識別子です。
     * @param[in] _leaseSeconds 新しい期限です。
     * @return 成功した場合は true です。
     */
    virtual bool Update(std::uint16_t _id, std::uint32_t _leaseSeconds) = 0;
    /**
     * @brief ピンホールを削除します。
     * @details 指定IDの受信許可を実装先へ削除要求し、削除できたかを返します。
     * @param[in] _id 識別子です。
     * @return 成功した場合は true です。
     */
    virtual bool Remove(std::uint16_t _id) = 0;
    /**
     * @brief 最後のエラーを取得します。
     * @details 実装先が直近の操作失敗で記録した説明文字列を返します。
     * @return エラーの説明です。
     */
    virtual std::string GetLastError() const = 0;
    /**
     * @brief 発見したルーターの表示名を取得します。
     * @details 実装先が探索時に取得したルーター名を返します。
     * @return 表示名です。
     */
    virtual std::string GetRouterName() const = 0;
};
