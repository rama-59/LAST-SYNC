// UPnP ポートマッピングの非同期制御を定義します。
#pragma once

#include "IPortMapper.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

/** @brief ポートマッピング処理の状態です。 */
enum class PORT_MAPPING_STATUS : std::uint8_t
{
    DISABLED,
    WORKING,
    MAPPED,
    NOT_FOUND,
    CONFLICT,
    FAILED,
};

/** @brief UI が安全に読み取れるポートマッピング状態です。 */
struct PortMappingSnapshot
{
    PORT_MAPPING_STATUS m_status = PORT_MAPPING_STATUS::DISABLED;
    std::string m_externalIPv4;
    std::string m_message;
    bool m_isExternalAddressNonGlobal = false;
    bool m_isStopping = false;
};

/** @brief 起動ごとの UPnP ポートマッピングを管理します。 */
class PortMappingService
{
public:
    using PortMapperFactory = std::function<std::unique_ptr<IPortMapper>()>;
    using LocalIPv4Supplier = std::function<std::optional<std::string>()>;

    /**
     * @brief 既定の UPnP 実装とLAN IPv4取得でサービスを作ります。
     * @details UPnP マッパー生成と経路選択 IPv4 取得を既定の依存として設定します。
     */
    PortMappingService();
    /**
     * @brief テスト用依存を注入してサービスを作ります。
     * @details マッパー生成・IPv4取得関数を保持し、ワーカーと共有する状態を作ります。
     * @param[in] _mapperFactory マッパー生成関数です。
     * @param[in] _localIPv4Supplier LAN IPv4取得関数です。
     */
    PortMappingService(PortMapperFactory _mapperFactory, LocalIPv4Supplier _localIPv4Supplier);
    // サービス終了時に停止を要求し、所有設定の削除を最大3秒待ちます。
    ~PortMappingService();
    // コピー構築を禁止し、ワーカーと設定の管理主体が複製されることを防ぎます。
    PortMappingService(const PortMappingService&) = delete;
    // コピー代入を禁止し、別サービスのワーカー管理状態への置き換えを防ぎます。
    PortMappingService& operator=(const PortMappingService&) = delete;
    /**
     * @brief この実行中だけのマッピング要求を開始します。
     * @details ワーカーで既存設定の再利用・競合・追加を判定して結果を保存し、停止時は自身が追加した設定だけを削除します。
     * @param[in] _listenPort UDP待受ポートです。
     * @return ワーカーを開始できた場合trueです。
     */
    bool Start(std::uint16_t _listenPort);
    /**
     * @brief 停止と所有マッピングの削除を非同期で要求します。
     * @details 停止フラグと表示を更新し、条件変数で待機中のワーカーを起こします。
     */
    void RequestStop();
    /**
     * @brief 停止を待機します。
     * @details 停止要求後に完了を待ち、終了済みなら join、時間切れなら共有状態を保持したまま detach します。
     * @param[in] _maxWait 最大待機時間です。
     */
    void Stop(std::chrono::milliseconds _maxWait = std::chrono::seconds(3));
    /**
     * @brief ワーカーが実行または停止処理中かを返します。
     * @details 共有状態をロックし、完了フラグの反転を返します。
     * @return 実行中ならtrueです。
     */
    bool IsRunning() const;
    /**
     * @brief 現在状態のコピーを返します。
     * @details ロック中にコピーを取得し、UIがワーカーの更新中データを直接参照しないようにします。
     * @return UI用状態です。
     */
    PortMappingSnapshot GetStatus() const;
private:
    struct SharedState;
    PortMapperFactory m_mapperFactory;
    LocalIPv4Supplier m_localIPv4Supplier;
    std::shared_ptr<SharedState> m_state;
};
