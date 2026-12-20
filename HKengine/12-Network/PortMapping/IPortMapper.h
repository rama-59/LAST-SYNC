// UPnP 実装とサービスを分離するポートマッパー抽象です。
#pragma once

#include <cstdint>
#include <optional>
#include <string>

/** @brief 既存マッピングの照会結果です。 */
enum class PORT_MAPPING_LOOKUP_RESULT : std::uint8_t
{
    NOT_FOUND,
    UNAVAILABLE,
    FOUND,
    ERROR_VALUE,
};

/** @brief UPnP 静的ポートマッピングの比較に必要な情報です。 */
struct PortMappingEntry
{
    std::uint16_t m_externalPort = 0;
    std::uint16_t m_internalPort = 0;
    std::string m_internalAddress;
    std::string m_protocol;
    std::string m_description;
    bool m_isEnabled = false;
};

/** @brief 実ルーターアクセスを抽象化します。各インスタンスはワーカースレッドだけで使用します。 */
class IPortMapper
{
public:
    // 実装を基底型から安全に破棄するための仮想デストラクターです。
    // 派生マッパーの解放処理を呼び、基底側の破棄は既定処理に任せます。
    virtual ~IPortMapper() = default;
    /**
     * @brief 既存マッピングを照会します。
     * @details 指定UDP外側ポートの転送設定を実装先で照会し、見つかった場合は出力項目へ格納します。
     * @param[in] _externalPort UDP外側ポートです。
     * @param[out] _entry 見つかった項目です。
     * @return 照会結果です。
     */
    virtual PORT_MAPPING_LOOKUP_RESULT FindExisting(std::uint16_t _externalPort, PortMappingEntry& _entry) = 0;
    /**
     * @brief マッピングを追加します。
     * @details 内外ポート・転送先・有効状態などを実装先へ渡し、ルーターへの登録結果を返します。
     * @param[in] _entry 追加内容です。
     * @return 成功ならtrueです。
     */
    virtual bool Add(const PortMappingEntry& _entry) = 0;
    /**
     * @brief マッピングを削除します。
     * @details 指定された外側UDPポートの転送設定を実装先へ削除要求し、結果を返します。
     * @param[in] _externalPort UDP外側ポートです。
     * @return 成功ならtrueです。
     */
    virtual bool Remove(std::uint16_t _externalPort) = 0;
    /**
     * @brief ルーター外側IPv4を返します。
     * @details 実装先がルーターから取得した外側IPv4を返し、取得できなければ空のoptionalを返します。
     * @return 取得できたIPv4です。
     */
    virtual std::optional<std::string> GetExternalIPv4() = 0;
    /**
     * @brief 直近の失敗詳細を返します。
     * @details 実装先が直近の操作失敗で記録した説明文字列を返します。
     * @return エラー詳細です。
     */
    virtual std::string GetLastError() const = 0;
};
