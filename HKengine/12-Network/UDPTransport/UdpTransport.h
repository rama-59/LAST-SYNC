#pragma once

#include <cstdint>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>

#include "12-Network/SocketPlatform.h"

#include "12-Network/Address/EndpointCandidateSet.h"
#include "12-Network/Address/ListenAddressMode.h"
#include "12-Network/INetworkTransport.h"

/** @brief UDPソケットでIPv4/IPv6の候補へ送受信するTransportです。 */
class UdpTransport : public INetworkTransport
{
public:
    // UDP Transportのコピー構築を禁止します。
    // ソケットとWinsockの所有状態を複製し、二重解放することを防ぎます。
    UdpTransport(const UdpTransport&) = delete;
    // UDP Transportのコピー代入を禁止します。
    // 使用中のソケット所有権が別インスタンスの状態で上書きされることを防ぎます。
    UdpTransport& operator=(const UdpTransport&) = delete;
    // UDP Transportのムーブ構築を禁止します。
    // ソケットや経路情報の所有状態をインスタンス間で移動させない設計です。
    UdpTransport(UdpTransport&&) = delete;
    // UDP Transportのムーブ代入を禁止します。
    // 使用中の通信資源を別インスタンスからの代入で置き換えない設計です。
    UdpTransport& operator=(UdpTransport&&) = delete;
    /**
     * @brief UDP Transportを生成します。
     * @details IPv6/IPv4共用ソケットを作り、失敗時はIPv4へ切り替え、非ブロッキング受信と経路情報を設定します。
     * @param[in] _localClientId 自身のクライアントIDです。
     */
    explicit UdpTransport(ClientId _localClientId);
    /**
     * @brief UDP Transportを破棄します。
     * @details 有効なソケットを閉じ、Winsock初期化済みの場合だけWSACleanupを呼びます。
     */
    ~UdpTransport() override;
    /**
     * @brief 指定ポートで待受を開始します。
     * @details 指定したアドレス族でANYアドレスへbindし、ポート0指定時も実際の割当ポートを保存します。
     * @param[in] _port ポート番号です。
     * @param[in] _mode 待受モードです。
     * @return 成功時trueです。
     */
    bool Bind(std::uint16_t _port, LISTEN_ADDRESS_MODE _mode = LISTEN_ADDRESS_MODE::DUAL_STACK);
    /**
     * @brief IPv4ループバックだけで待受を開始します。
     * @details ローカル試験用に127.0.0.1へ束縛し、失敗してもANYアドレスへ切り替えません。
     * @param[in] _port ポート番号です。0ならOSが未使用ポートを選びます。
     * @return 127.0.0.1へ束縛できた場合trueです。
     */
    bool BindLoopback(std::uint16_t _port);
    /**
     * @brief ホストを解決し接続候補を登録します。
     * @details ホスト1件をリストに包み、名前解決と候補登録をConnectHostsへ委譲します。
     * @param[in] _destination 宛先IDです。
     * @param[in] _host ホスト名またはIPです。
     * @param[in] _port ポート番号です。
     * @return 成功時trueです。
     */
    bool Connect(ClientId _destination, const std::string& _host, std::uint16_t _port);
    /**
     * @brief 複数ホストを解決し接続候補を登録します。
     * @details 空でない各ホストを名前解決し、集めた候補をConnectResolvedEndpointsへ渡します。
     * @param[in] _destination 宛先IDです。
     * @param[in] _hosts ホスト名またはIPの一覧です。
     * @param[in] _port ポート番号です。
     * @return 候補を登録できた場合trueです。
     */
    bool ConnectHosts(ClientId _destination, const std::vector<std::string>& _hosts, std::uint16_t _port);
    /**
     * @brief IPv6とIPv4の各ホストを指定したアドレス族だけで解決します。
     * @details IPv6欄からはIPv6、IPv4欄からはIPv4の解決結果を集め、共通の候補登録へ渡します。
     * @param[in] _destination 宛先IDです。
     * @param[in] _ipv6Host IPv6用ホストです。
     * @param[in] _ipv4Host IPv4用ホストです。
     * @param[in] _port ポート番号です。
     * @return 候補を登録できた場合trueです。
     */
    bool ConnectAddressPair(ClientId _destination, const std::string& _ipv6Host, const std::string& _ipv4Host, std::uint16_t _port);
    // ACKなしのUDPパケットを送ります。
    // ACK値を0としてSendWithAckへ渡し、共通ヘッダーを付けたUDP送信を行います。
    void Send(ClientId _destination, PACKET_TYPE _packetType, DELIVERY_MODE _deliveryMode, std::span<const std::uint8_t> _payload) override;
    // 有効候補すべてへ同一データグラムを送ります。
    // 本文長を検証して種類・長さ・ACKのヘッダーを付け、有効候補へ送信します。未確定中は直近データを保存します。
    void SendWithAck(ClientId _destination, PACKET_TYPE _packetType, DELIVERY_MODE _deliveryMode, std::span<const std::uint8_t> _payload, std::uint16_t _reliableAck) override;
    // 4引数コールバックで受信します。
    // ACK付き受信処理を呼び、コールバックではACK以外の4引数だけを通知します。
    void PollReceive(const ReceiveCallback& _callback) override;
    // 受信を検証して候補を確定し、コールバックへ渡します。
    // 件数上限までUDPを読み、長さ・経路情報を検証します。登録経路から送信元を特定して本文とACKを通知します。
    void PollReceiveWithAck(const ReceiveCallbackWithAck& _callback) override;
    // 時間経過で次候補を有効にし、直近パケットを送ります。
    // 相手ごとの試行時間を進め、新しく有効になった候補にだけ保存済みの直近パケットを送ります。
    void Update(NetworkProtocol::ConnectionDuration _elapsedTime) override;
    // 内部イベントを1件取得します。
    // イベントキューの先頭を取り出して削除し、キューが空ならfalseを返します。
    bool PollEvent(NetworkTransportEvent& _outEvent) override;
    // 確定済み単独エンドポイントを登録します。
    // 既存候補を指定Endpointへ置き換え、その1件を直ちに確定済みの経路として登録します。
    bool RegisterEndpoint(ClientId _clientId, const NetworkEndpoint& _endpoint) override;
    // サーバー側の未確定候補を即時有効で追加します。
    // 既存候補を置き換えず、待ち時間0の候補追加処理へ指定Endpointを渡します。
    bool AddEndpointCandidate(ClientId _clientId, const NetworkEndpoint& _endpoint) override;
    // ClientIdが所有する候補をすべて解除します。
    // 相手の候補状態を消し、そのClientIdへ対応する全アドレスの逆引き登録も削除します。
    bool UnregisterEndpoint(ClientId _clientId) override;
    /**
     * @brief 現在の待受モードを取得します。
     * @details 実際に設定された待受アドレス族のモードを返します。
     * @return 待受モードです。
     */
    LISTEN_ADDRESS_MODE GetListenAddressMode() const;
    /**
     * @brief IPv4専用フォールバック中か取得します。
     * @details 初期化時に共用ソケットからIPv4専用へ自動退避したかを返します。
     * @return IPv4専用時trueです。
     */
    bool HasIPv4Fallback() const;
    /**
     * @brief 実際に束縛したポートを取得します。
     * @details bind後にOSから取得して保存したポート番号を返します。
     * @return ポート番号です。
     */
    std::uint16_t GetBoundPort() const;
private:
    // ソケットの作り直しと所有権は共通処理に集め、既存Bindの公開動作を維持します。
    bool BindSocket(std::uint16_t _port, LISTEN_ADDRESS_MODE _mode, bool _isLoopbackOnly);

    struct SocketRoute
    {
        sockaddr_in6 m_remoteAddress{};
        sockaddr_in6 m_localAddress{}; // sin6_familyが0ならOSによる送信元選択を使用します。
        std::uint32_t m_localInterfaceIndex = 0;
    };
    struct EndpointState
    {
        EndpointCandidateSet m_candidates;
        std::unordered_map<SocketEndpointKey, SocketRoute, SocketEndpointKeyHash> m_addresses;
        std::vector<std::uint8_t> m_lastPacket;
        // 相手ごとの送信経路状態を初期化する関数
        // 候補集合の所有権を受け取り、アドレス対応表と直近パケットは空で開始します。
        explicit EndpointState(EndpointCandidateSet _candidates) : m_candidates(std::move(_candidates)) {}
    };
    // 候補をIPv6優先で並べ、実ソケットで使える候補だけ登録します。
    // 重複と利用できないアドレス族を除き、件数を制限して時間差で試す候補を登録します。
    bool ConnectResolvedEndpoints(ClientId _destination, std::vector<NetworkEndpoint> _endpoints);
    // 文字列エンドポイントを候補集合と逆引き表へ追加します。
    // アドレスと所有競合を検証し、送信経路・ClientId別候補・アドレス逆引きを登録または置換します。
    bool AddCandidate(ClientId _clientId, const NetworkEndpoint& _endpoint, bool _replace, NetworkProtocol::ConnectionDuration _delay);
    // ソケットごとに、受信先IPの取得と返信元IPの指定を有効にします。
    // WSARecvMsg・WSASendMsgを取得し、受信先IPと返信元IPを扱う補助情報を有効にします。
    bool ConfigurePacketInfo();
    // 受信時のローカル情報を、送信時に使うソケットアドレスへ変換します。
    // ローカルIP指定があれば相手とのアドレス族一致を確認し、返信元IPとインターフェースを経路へ保存します。
    bool ApplyLocalAddress(const NetworkEndpoint& _endpoint, SocketRoute& _route) const;
    // IPv4フォールバックも含めてデータグラムを送ります。
    // 必要に応じてIPv4形式へ戻し、返信元IP未指定ならsendto、指定済みなら補助情報付きで送信します。
    bool SendPacket(const SocketRoute& _route, std::span<const std::uint8_t> _packet);
    // sockaddr_in6がIPv4-mappedか判定します。
    // IPv6アドレスの先頭10バイトが0、次の2バイトが0xffかを確認します。
    bool IsIpv4Mapped(const sockaddr_in6& _endpoint) const;
    // 指定ClientIdの逆引き候補を、必要なら1つ残して消します。
    // 逆引き表を走査して指定IDの登録を削除し、除外キーがあればその経路だけを残します。
    void RemoveReverseCandidates(ClientId _clientId, const SocketEndpointKey* _exceptEndpoint);
    ClientId m_localClientId = INVALID_CLIENT_ID;
    SocketHandle m_socket = INVALID_SOCKET_HANDLE;
#ifdef _WIN32
    LPFN_WSARECVMSG m_receiveMessage = nullptr;
    LPFN_WSASENDMSG m_sendMessage = nullptr;
#endif
    std::unordered_map<ClientId, EndpointState> m_endpoints;
    std::unordered_map<SocketEndpointKey, ClientId, SocketEndpointKeyHash> m_endpointClientIds;
    std::queue<NetworkTransportEvent> m_events;
    int m_errorCode = 0;
    bool m_isWinsockInitialized = false;
    bool m_isIpv4Fallback = false;
    bool m_isIpv4Socket = false;
    LISTEN_ADDRESS_MODE m_listenAddressMode = LISTEN_ADDRESS_MODE::DUAL_STACK;
    std::uint16_t m_boundPort = 0;
};

