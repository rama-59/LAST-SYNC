// 起動中だけ利用する IPv6 UPnP ピンホールの非同期制御を定義します。
#pragma once

#include "IIPv6PinholeMapper.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

/** @brief IPv6 ピンホールの表示状態です。 */
enum class IPV6_PINHOLE_STATUS : std::uint8_t
{
    DISABLED,
    WORKING,
    SUPPORTED,
    ACTIVE,
    NOT_FOUND,
    UNSUPPORTED,
    FAILED,
};

/** @brief UI が読み取る IPv6 ピンホール状態です。 */
struct IPv6PinholeSnapshot
{
    IPV6_PINHOLE_STATUS m_status = IPV6_PINHOLE_STATUS::DISABLED;
    std::string m_internalAddress;
    std::uint16_t m_internalPort = 0;
    std::string m_routerName;
    std::string m_message;
    std::optional<std::uint16_t> m_pinholeId;
    std::uint32_t m_leaseSeconds = 120;
    bool m_isStopping = false;
};

/** @brief 明示要求された IPv6 UDP ピンホールをワーカー内で管理します。 */
class IPv6PinholeService
{
public:
    using MapperFactory = std::function<std::unique_ptr<IIPv6PinholeMapper>()>;
    using LocalAddressValidator = std::function<bool(const std::string&)>;
    using NowProvider = std::function<std::chrono::steady_clock::time_point()>;

    /**
     * @brief 実マッパーとローカル IPv6 確認処理を設定します。ネットワーク操作は行いません。
     * @details UPnP マッパー生成と、現在のグローバル IPv6 を照合する関数を設定します。
     */
    IPv6PinholeService();
    /**
     * @brief テスト可能な依存を設定します。
     * @details 依存関数と共有状態を保持し、更新間隔を1ms以上に補正します。時刻取得が空なら単調時計を使います。
     * @param[in] _mapperFactory マッパー生成関数です。
     * @param[in] _addressValidator 現在のローカルアドレス確認関数です。
     * @param[in] _renewalInterval 更新間隔です。
     * @param[in] _nowProvider リース判定用の単調時刻取得関数です。
     */
    IPv6PinholeService(MapperFactory _mapperFactory, LocalAddressValidator _addressValidator,
        std::chrono::milliseconds _renewalInterval = std::chrono::seconds(60),
        NowProvider _nowProvider = [] { return std::chrono::steady_clock::now(); });
    /**
     * @brief ワーカーに停止を要求して最大3秒待ちます。
     * @details Stop を呼び、ピンホールの後片付けを最大3秒待ちます。
     */
    ~IPv6PinholeService();
    // コピー構築を禁止し、ワーカーとピンホールの管理主体が複製されることを防ぎます。
    IPv6PinholeService(const IPv6PinholeService&) = delete;
    // コピー代入を禁止し、別サービスのワーカー管理状態への置き換えを防ぎます。
    IPv6PinholeService& operator=(const IPv6PinholeService&) = delete;

    /**
     * @brief 読み取り専用の検出を非同期に開始します。
     * @details Launch を検出専用モードで呼び、ピンホールを追加せず対応状況を調べます。
     * @return 開始できた場合trueです。
     */
    bool Probe();
    /**
     * @brief 指定したローカル IPv6/UDP ポートの公開を非同期に開始します。
     * @details IPv6 が空またはポートが0なら拒否し、それ以外は公開モードで Launch を呼びます。
     * @param[in] _localIPv6 現在利用中のグローバルIPv6です。
     * @param[in] _port UDP待受ポートです。
     * @return 開始できた場合trueです。
     */
    bool Start(const std::string& _localIPv6, std::uint16_t _port);
    /**
     * @brief 停止と有効な自分の ID の削除を非同期に要求します。
     * @details 停止要求を記録して表示を停止中にし、条件変数でワーカーの待機を解除します。
     */
    void RequestStop();
    /**
     * @brief 停止を最大待機時間まで待ちます。
     * @details 停止要求後に完了を待ち、完了時は join、時間切れ時は共有状態を保持して detach します。
     * @param[in] _maxWait 最大待機時間です。
     */
    void Stop(std::chrono::milliseconds _maxWait = std::chrono::seconds(3));
    /**
     * @brief ワーカーが実行中か返します。
     * @details 共有状態をロックし、ワーカーが未完了なら true を返します。
     * @return 実行中ならtrueです。
     */
    bool IsRunning() const;
    /**
     * @brief 現在状態をコピーして返します。
     * @details ロック中に状態をコピーし、既知の期限を過ぎた Active は Failed にしてIDを除いて返します。
     * @return UI用状態です。
     */
    IPv6PinholeSnapshot GetStatus() const;

private:
    struct SharedState;
    /**
     * @brief 検出または公開ワーカーを開始します。
     * @details 探索結果を公開し、公開モードではピンホールを追加・定期更新します。停止・失敗時は所有IDを後片付けします。
     * @param[in] _address 公開先です。
     * @param[in] _port UDPポートです。
     * @param[in] _isProbe 検出だけならtrueです。
     * @return 開始できた場合trueです。
     */
    bool Launch(std::string _address, std::uint16_t _port, bool _isProbe);

    MapperFactory m_mapperFactory;
    LocalAddressValidator m_addressValidator;
    std::chrono::milliseconds m_renewalInterval;
    NowProvider m_nowProvider;
    std::shared_ptr<SharedState> m_state;
};
