#pragma once

#include <cstdint>
#include <array>
#include <string>
#include <vector>

#include "12-Network/NetworkProtocol.h"
#include "12-Network/NetworkEndpoint.h"

/**
 * @brief クライアント接続に使用する変更可能な設定です。
 */
struct ClientSettings
{
    std::string m_lobbyUrl = "tcp://127.0.0.1:28081"; // Local lobby; override with settings or --lobby-url.
    std::string m_serverAddress = "127.0.0.1"; //!< 接続先サーバーのIPv4/IPv6アドレスまたはホスト名です。
    std::uint16_t m_serverPort = NetworkProtocol::DEFAULT_SERVER_PORT; //!< 接続先サーバーのUDPポートです。
    std::string m_serverIpv6Address; //!< IPv6の接続候補です。IPv4候補と同じサーバーを指定します。
    std::string m_serverIpv4Address; //!< IPv6で接続できない場合のIPv4候補です。

    /**
     * @brief 接続先サーバーの候補を取得します。
     * @details 空でないIPv6・IPv4候補を順に追加し、両方空の場合だけServerAddressを使います。
     * @return IPv6候補、IPv4候補の順のリストです。名前解決後の試行順はTransportが決定します。
     */
    std::vector<std::string> GetServerHosts() const
    {
        std::vector<std::string> hosts;
        if (!m_serverIpv6Address.empty())
        {
            hosts.push_back(m_serverIpv6Address);
        }
        if (!m_serverIpv4Address.empty())
        {
            hosts.push_back(m_serverIpv4Address);
        }
        // 個別候補を指定している場合は、保存済みの単独アドレスを混ぜません。
        if (hosts.empty() && !m_serverAddress.empty())
        {
            hosts.push_back(m_serverAddress);
        }
        return hosts;
    }

    /** @brief 登録する接続候補をロビーとログで同じ表記にします。 */
    std::string GetEndpointLabel() const
    {
        std::string label;
        for (const std::string& host : GetServerHosts())
        {
            if (!label.empty())
            {
                label += " / ";
            }
            label += FormatEndpoint(NetworkEndpoint{ host, m_serverPort });
        }
        return label;
    }
};

/** @brief 画面で選ぶ接続方法です。旧設定ファイルの番号とは区別します。 */
enum class ClientConnectionProfileId : std::uint8_t
{
    Server = 1,
    SamePc = 2,
    Lan = 3,
};

/** @brief 接続方法に対応する設定です。未登録の接続先は選択できません。 */
struct ClientConnectionProfile
{
    ClientConnectionProfileId m_id = ClientConnectionProfileId::Server;
    ClientSettings m_settings;
    bool m_isConfigured = false;

    const char* GetLabel() const
    {
        switch (m_id)
        {
        case ClientConnectionProfileId::Server:
            return "1  SERVER";
        case ClientConnectionProfileId::SamePc:
            return "2  SAME PC";
        case ClientConnectionProfileId::Lan:
            return "3  LAN";
        }
        return "UNKNOWN";
    }
};

/** @brief 保存済みの接続先を保持し、選択番号だけを別途管理します。 */
struct ClientConnectionProfiles
{
    std::array<ClientConnectionProfile, 3> m_entries{
        ClientConnectionProfile{ ClientConnectionProfileId::Server },
        ClientConnectionProfile{ ClientConnectionProfileId::SamePc },
        ClientConnectionProfile{ ClientConnectionProfileId::Lan },
    };
    ClientConnectionProfileId m_selectedProfile = ClientConnectionProfileId::SamePc;

    ClientConnectionProfile* Find(ClientConnectionProfileId _id)
    {
        for (ClientConnectionProfile& profile : m_entries)
        {
            if (profile.m_id == _id)
            {
                return &profile;
            }
        }
        return nullptr;
    }

    const ClientConnectionProfile* Find(ClientConnectionProfileId _id) const
    {
        for (const ClientConnectionProfile& profile : m_entries)
        {
            if (profile.m_id == _id)
            {
                return &profile;
            }
        }
        return nullptr;
    }
};


