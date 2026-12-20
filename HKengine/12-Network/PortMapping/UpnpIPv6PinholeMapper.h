#pragma once

#include "IIPv6PinholeMapper.h"

#include <memory>

/** @brief Windows UPnP COM を使用する IPv6 ピンホールマッパーです。 */
class UpnpIPv6PinholeMapper final : public IIPv6PinholeMapper
{
public:
    /**
     * @brief 現在のワーカースレッドで COM を初期化します。
     * @details COM をマルチスレッド方式で初期化し、成功フラグまたはエラーを保持します。
     */
    UpnpIPv6PinholeMapper();
    /**
     * @brief 同じワーカースレッドで COM 参照を解放します。
     * @details サービス参照を解放し、このインスタンスで初期化できたCOMを終了します。
     */
    ~UpnpIPv6PinholeMapper() override;
    /**
     * @brief IGD と WANIPv6FirewallControl サービスを探索します。
     * @details IGDのサービスを探索し、GetFirewallStatus でファイアウォール有効状態と追加許可を確認します。
     * @return 利用可能状態です。
     */
    IPV6_PINHOLE_AVAILABILITY Discover() override;
    /**
     * @brief UDP ピンホールを追加します。
     * @details IPv6・ポート・期限を検証して AddPinhole を呼び、応答のIDが16ビット範囲内か確認します。
     * @param[in] _request 宛先 IPv6、ポート、期限です。
     * @return 成功時の識別子です。
     */
    std::optional<std::uint16_t> Add(const IPv6PinholeRequest& _request) override;
    /**
     * @brief ピンホールの期限を延長します。
     * @details サービスの準備状態と期限範囲を確認し、IDと新期限を UpdatePinhole へ渡します。
     * @param[in] _id 識別子です。
     * @param[in] _leaseSeconds 新しい期限です。
     * @return 成功した場合は true です。
     */
    bool Update(std::uint16_t _id, std::uint32_t _leaseSeconds) override;
    /**
     * @brief ピンホールを削除します。
     * @details サービスの準備状態を確認し、指定IDを DeletePinhole へ渡します。
     * @param[in] _id 識別子です。
     * @return 成功した場合は true です。
     */
    bool Remove(std::uint16_t _id) override;
    /**
     * @brief 最後のエラーを取得します。
     * @details 内部状態に保存したエラー文字列をコピーして返します。
     * @return エラーの説明です。
     */
    std::string GetLastError() const override;
    /**
     * @brief 発見したルーターの表示名を取得します。
     * @details 探索で保存したルーター名をコピーして返します。
     * @return 表示名です。
     */
    std::string GetRouterName() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
