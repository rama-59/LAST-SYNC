// 【このファイルの役割】
// UDPの1回分の送信・受信を担当します。UDPでは、送信成功だけでは相手への到着を確認できません。
// 再送・順序管理はReliableTransport、接続成立やタイムアウトはClientConnectionなどが担当します。
// Endpointは「IPアドレスとポート番号」、ClientIdはアプリ内で相手を識別する番号です。
//
// 【クライアントの処理順】
// Connect系で接続先の候補を登録 → Sendで有効な候補へ送信 → PollReceiveで応答を受信。
// Updateは時間差で次の候補を有効にし、保存した直近パケットをその候補にも送ります。
// 応答によって候補が確定すると、それ以降は採用した1経路だけを使います。
//
// 【送受信データの形】
// [PacketHeader: 種類・本文サイズ・累積ACK] + [payload: ゲーム側が作った本文]。
// ここでは外側の形式を検証し、本文の意味や値の検証は受信コールバックの先へ任せます。

#include "UdpTransport.h"

#include "02-Debug/Logger.h"
#include "12-Network/Address/AddressResolver.h"
#include "12-Network/Address/SocketAddressUtility.h"
#include "12-Network/Packet/PacketHeaderSerializer.h"
#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"

#include <algorithm>
#include <array>
#include <cstring>

#ifdef _WIN32
#include <MSWSock.h>
#include <mstcpip.h>
#pragma comment(lib, "Ws2_32.lib")
#endif

// Winsockとdual-stack UDPソケットを初期化します。
// IPv6/IPv4共用ソケットを作り、失敗時はIPv4へ切り替え、非ブロッキング受信と経路情報を設定します。
UdpTransport::UdpTransport(ClientId _localClientId) : m_localClientId(_localClientId)
{
#ifdef _WIN32
    WSADATA data{};
    const int result = WSAStartup(MAKEWORD(2, 2), &data);
    if (result != 0)
    {
        m_errorCode = result;
        return;
    }
    m_isWinsockInitialized = true;
#endif
    // まず1つのIPv6ソケットで両アドレス族を扱い、利用できない場合だけIPv4へ退避します。
    m_socket = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    if (m_socket != INVALID_SOCKET_HANDLE)
    {
        int onlyV6 = 0;
        if (setsockopt(m_socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&onlyV6), sizeof(onlyV6)) == SOCKET_OPERATION_FAILED)
        {
            CloseSocket(m_socket);
            m_socket = INVALID_SOCKET_HANDLE;
        }
    }
    if (m_socket == INVALID_SOCKET_HANDLE)
    {
        m_isIpv4Fallback = true;
        m_isIpv4Socket = true;
        m_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    }
    if (m_socket == INVALID_SOCKET_HANDLE)
    {
        m_errorCode = GetSocketError();
        return;
    }
    // 到達不能通知がUDP受信の接続リセットとして現れる動作を抑え、接続判定は上位層に任せます。
#ifdef _WIN32
    BOOL noReset = FALSE;
    DWORD bytes = 0;
    WSAIoctl(m_socket, SIO_UDP_CONNRESET, &noReset, sizeof(noReset), nullptr, 0, &bytes, nullptr, nullptr);
#endif
    bool configured = SetSocketNonBlocking(m_socket);
    if (configured)
    {
        configured = ConfigurePacketInfo();
    }
    if (!configured)
    {
        CloseSocket(m_socket);
        m_socket = INVALID_SOCKET_HANDLE;
    }
}

// ソケットごとに、受信先IPの取得と返信元IPの指定を有効にします。
// WSARecvMsg・WSASendMsgを取得し、受信先IPと返信元IPを扱う補助情報を有効にします。
bool UdpTransport::ConfigurePacketInfo()
{
#ifdef _WIN32
    m_receiveMessage = nullptr;
    m_sendMessage = nullptr;
    // 通常のrecvfrom/sendtoに加え、受信先IP・返信元IPという補助情報を扱える関数を取得します。
    // 関数ポインターは使用中のソケットに対してWinsockから問い合わせます。
    GUID receiveId = WSAID_WSARECVMSG;
    GUID sendId = WSAID_WSASENDMSG;
    DWORD bytes = 0;
    if (WSAIoctl(m_socket, SIO_GET_EXTENSION_FUNCTION_POINTER, &receiveId, sizeof(receiveId),
        &m_receiveMessage, sizeof(m_receiveMessage), &bytes, nullptr, nullptr) == SOCKET_OPERATION_FAILED)
    {
        return false;
    }
    if (WSAIoctl(m_socket, SIO_GET_EXTENSION_FUNCTION_POINTER, &sendId, sizeof(sendId),
        &m_sendMessage, sizeof(m_sendMessage), &bytes, nullptr, nullptr) == SOCKET_OPERATION_FAILED)
    {
        return false;
    }

    DWORD enabled = 1;
    if (!m_isIpv4Socket)
    {
        if (setsockopt(m_socket, IPPROTO_IPV6, IPV6_PKTINFO,
            reinterpret_cast<const char*>(&enabled), sizeof(enabled)) == SOCKET_OPERATION_FAILED)
        {
            return false;
        }
    }
    if (setsockopt(m_socket, IPPROTO_IP, IP_PKTINFO,
        reinterpret_cast<const char*>(&enabled), sizeof(enabled)) == SOCKET_OPERATION_FAILED)
    {
        // IPv4自体が無効な環境では、IPv6の通信まで失敗させません。
        if (m_isIpv4Socket || GetSocketError() != WSAEINVAL)
        {
            return false;
        }
        const SocketHandle ipv4Probe = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (ipv4Probe != INVALID_SOCKET_HANDLE)
        {
            CloseSocket(ipv4Probe);
            return false;
        }
        if (GetSocketError() != WSAEAFNOSUPPORT)
        {
            return false;
        }
    }
    return true;
#else
    const int enabled = 1;
    if (!m_isIpv4Socket)
    {
        if (setsockopt(m_socket, IPPROTO_IPV6, IPV6_RECVPKTINFO,
            &enabled, sizeof(enabled)) != 0)
        {
            return false;
        }
    }
    if (setsockopt(m_socket, IPPROTO_IP, IP_PKTINFO, &enabled, sizeof(enabled)) != 0)
    {
        const int error = errno;
        if (m_isIpv4Socket || (error != EINVAL && error != ENOPROTOOPT && error != EAFNOSUPPORT))
        {
            return false;
        }
        // IPv4が使えるのに補助情報を設定できなければdual-stack起動を成功扱いにしません。
        const SocketHandle probe = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (probe != INVALID_SOCKET_HANDLE)
        {
            CloseSocket(probe);
            return false;
        }
        if (errno != EAFNOSUPPORT)
        {
            return false;
        }
    }
    return true;
#endif
}

// UDPソケットとWinsockを解放します。
// 有効なソケットを閉じ、Winsock初期化済みの場合だけWSACleanupを呼びます。
UdpTransport::~UdpTransport()
{
    if (m_socket != INVALID_SOCKET_HANDLE)
    {
        CloseSocket(m_socket);
    }
#ifdef _WIN32
    if (m_isWinsockInitialized)
    {
        WSACleanup();
    }
#endif
}

// 指定モードで待受を開始します。
// 指定したアドレス族でANYアドレスへbindし、ポート0指定時も実際の割当ポートを保存します。
bool UdpTransport::Bind(std::uint16_t _port, LISTEN_ADDRESS_MODE _mode)
{
    // 従来の呼び出しは、指定されたアドレス族のANY待受をそのまま使用します。
    return BindSocket(_port, _mode, false);
}

bool UdpTransport::BindLoopback(std::uint16_t _port)
{
    // IPv4専用ソケットへ作り直す既存処理を使い、IPv6のANY待受を残しません。
    return BindSocket(_port, LISTEN_ADDRESS_MODE::IPV4_ONLY, true);
}

bool UdpTransport::BindSocket(std::uint16_t _port, LISTEN_ADDRESS_MODE _mode, bool _isLoopbackOnly)
{
    if (m_socket == INVALID_SOCKET_HANDLE)
    {
        // 初期化できなかったソケットにはbindを要求できません。
        return false;
    }

    if (_isLoopbackOnly)
    {
        if (_mode != LISTEN_ADDRESS_MODE::IPV4_ONLY)
        {
            // この専用経路はIPv4限定です。未対応の指定をANY待受へ広げません。
            return false;
        }
    }

    if (m_isIpv4Fallback)
    {
        if (_mode == LISTEN_ADDRESS_MODE::IPV6_ONLY)
        {
            // IPv4へ退避済みの環境では、要求されたIPv6専用待受を満たせません。
            return false;
        }
    }

    // IPv4専用指定ではソケットそのものを作り直すため、非ブロッキング設定と補助情報の設定もやり直します。
    if (_mode == LISTEN_ADDRESS_MODE::IPV4_ONLY)
    {
        if (!m_isIpv4Socket)
        {
            CloseSocket(m_socket);
            m_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            m_isIpv4Socket = true;
            if (m_socket == INVALID_SOCKET_HANDLE)
            {
                // IPv4ソケットを作れなければ、別の待受範囲へ退避せず失敗させます。
                return false;
            }

            bool isConfigured = SetSocketNonBlocking(m_socket);
            if (isConfigured)
            {
                isConfigured = ConfigurePacketInfo();
            }

            if (!isConfigured)
            {
                CloseSocket(m_socket);
                m_socket = INVALID_SOCKET_HANDLE;
#ifdef _WIN32
                m_receiveMessage = nullptr;
                m_sendMessage = nullptr;
#endif
                // 不完全に設定されたソケットを残さず、所有するハンドルを無効化します。
                return false;
            }
        }
    }

    if (m_isIpv4Fallback)
    {
        m_listenAddressMode = LISTEN_ADDRESS_MODE::IPV4_ONLY;
    }
    else
    {
        m_listenAddressMode = _mode;
    }
    // ANYは特定のネットワークカードに限定しない待受アドレスです。
    // 同じポートへ届いた通信でも、実際にどのローカルIPが宛先だったかは受信時に取得します。
    sockaddr_storage address{};
    int size = 0;
    if (m_listenAddressMode == LISTEN_ADDRESS_MODE::IPV4_ONLY)
    {
        auto& ipv4 = reinterpret_cast<sockaddr_in&>(address);
        ipv4.sin_family = AF_INET;
        ipv4.sin_addr.s_addr = htonl(INADDR_ANY);
        if (_isLoopbackOnly)
        {
            // 明示的なローカル試験だけを127.0.0.1へ制限します。既存BindはANYのままです。
            ipv4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        }

        ipv4.sin_port = htons(_port);
        size = sizeof(ipv4);
    }
    else
    {
        auto& ipv6 = reinterpret_cast<sockaddr_in6&>(address);
        ipv6.sin6_family = AF_INET6;
        ipv6.sin6_addr = in6addr_any;
        ipv6.sin6_port = htons(_port);
        size = sizeof(ipv6);
        int onlyV6 = 0;
        if (m_listenAddressMode == LISTEN_ADDRESS_MODE::IPV6_ONLY)
        {
            onlyV6 = 1;
        }
        if (setsockopt(m_socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&onlyV6), sizeof(onlyV6)) == SOCKET_OPERATION_FAILED)
        {
            // 指定されたIPv6待受モードを設定できないソケットは公開しません。
            return false;
        }
    }
    if (bind(m_socket, reinterpret_cast<const sockaddr*>(&address), size) == SOCKET_OPERATION_FAILED)
    {
        // ポート競合やアドレス不一致では、待受範囲を変えず呼び出し元へ失敗を返します。
        return false;
    }
    // ポート0を指定した場合も、OSが実際に割り当てた待受ポートを取得します。
    sockaddr_storage actual{};
    SocketLength actualSize = sizeof(actual);
    if (getsockname(m_socket, reinterpret_cast<sockaddr*>(&actual), &actualSize) == 0)
    {
        m_boundPort = CreateNetworkEndpoint(actual).m_port;
    }
    return true;
}

// 単一ホストの接続候補を登録します。
// ホスト1件をリストに包み、名前解決と候補登録をConnectHostsへ委譲します。
bool UdpTransport::Connect(ClientId _destination, const std::string& _host, std::uint16_t _port)
{
    return ConnectHosts(_destination, { _host }, _port);
}

// 全ホストの解決済み候補をHappy Eyeballs順に登録します。
// 空でない各ホストを名前解決し、集めた候補をConnectResolvedEndpointsへ渡します。
bool UdpTransport::ConnectHosts(ClientId _destination, const std::vector<std::string>& _hosts, std::uint16_t _port)
{
    // 各ホストの名前解決結果を1つに集め、後段で共通の試行順と件数制限を適用します。
    std::vector<NetworkEndpoint> endpoints;
    for (const std::string& host : _hosts)
    {
        if (host.empty())
        {
            continue;
        }
        std::vector<NetworkEndpoint> resolved = ResolveEndpoints(host, _port);
        endpoints.insert(endpoints.end(), resolved.begin(), resolved.end());
    }
    return ConnectResolvedEndpoints(_destination, std::move(endpoints));
}

// 各設定欄の名前解決結果から対応するアドレス族だけを採用します。
// IPv6欄からはIPv6、IPv4欄からはIPv4の解決結果を集め、共通の候補登録へ渡します。
bool UdpTransport::ConnectAddressPair(ClientId _destination, const std::string& _ipv6Host, const std::string& _ipv4Host, std::uint16_t _port)
{
    std::vector<NetworkEndpoint> endpoints;
    // IPv6欄ではIPv6だけを採用し、ホスト名から別アドレス族が返っても混入させません。
    if (!_ipv6Host.empty())
    {
        std::vector<NetworkEndpoint> resolved = ResolveEndpoints(_ipv6Host, _port);
        for (const NetworkEndpoint& endpoint : resolved)
        {
            if (endpoint.m_ipAddress.find(':') != std::string::npos)
            {
                endpoints.push_back(endpoint);
            }
        }
    }
    // IPv4欄も同様にアドレス族を絞り、両欄の候補を共通の接続処理へ渡します。
    if (!_ipv4Host.empty())
    {
        std::vector<NetworkEndpoint> resolved = ResolveEndpoints(_ipv4Host, _port);
        for (const NetworkEndpoint& endpoint : resolved)
        {
            if (endpoint.m_ipAddress.find(':') == std::string::npos)
            {
                endpoints.push_back(endpoint);
            }
        }
    }
    return ConnectResolvedEndpoints(_destination, std::move(endpoints));
}

// 候補をIPv6優先で並べ、実ソケットで使える候補だけ登録します。
// 重複と利用できないアドレス族を除き、件数を制限して時間差で試す候補を登録します。
bool UdpTransport::ConnectResolvedEndpoints(ClientId _destination, std::vector<NetworkEndpoint> _endpoints)
{
    // IPv6とIPv4を交互に並べた後、現在のソケットと待受モードで扱えない候補を除きます。
    _endpoints = OrderForHappyEyeballs(std::move(_endpoints));
    if (m_isIpv4Socket || m_listenAddressMode == LISTEN_ADDRESS_MODE::IPV4_ONLY)
    {
        _endpoints.erase(std::remove_if(_endpoints.begin(), _endpoints.end(), [](const NetworkEndpoint& _e) { return _e.m_ipAddress.find(':') != std::string::npos; }), _endpoints.end());
    }
    else if (m_listenAddressMode == LISTEN_ADDRESS_MODE::IPV6_ONLY)
    {
        _endpoints.erase(std::remove_if(_endpoints.begin(), _endpoints.end(), [](const NetworkEndpoint& _e) { return _e.m_ipAddress.find(':') == std::string::npos; }), _endpoints.end());
    }
    // 名前解決結果が多い場合も、優先順の先頭から候補上限までだけを試します。
    if (_endpoints.size() > NetworkProtocol::MAX_ENDPOINT_CANDIDATES)
    {
        _endpoints.resize(NetworkProtocol::MAX_ENDPOINT_CANDIDATES);
    }
    // 1件目は以前の接続候補を置き換え、2件目以降は同じClientIdへ追加します。
    // 例: [IPv6-A, IPv4-A, IPv6-B]を別プレイヤーではなく、1相手への3経路として登録します。
    bool replace = true;
    for (const NetworkEndpoint& endpoint : _endpoints)
    {
        if (!AddCandidate(_destination, endpoint, replace, NetworkProtocol::HAPPY_EYEBALLS_ATTEMPT_DELAY))
        {
            return false;
        }
        replace = false;
    }
    // t=0候補は通常のSendで直ちに送るため、次回Updateの再送対象にはしません。
    if (!replace)
    {
        m_endpoints.at(_destination).m_candidates.TakeNewlyActivated();
    }
    return !replace;
}

// ACKなしのUDPパケットを送ります。
// ACK値を0としてSendWithAckへ渡し、共通ヘッダーを付けたUDP送信を行います。
void UdpTransport::Send(ClientId _destination, PACKET_TYPE _type, DELIVERY_MODE _mode, std::span<const std::uint8_t> _payload)
{
    SendWithAck(_destination, _type, _mode, _payload, 0);
}

// 有効候補すべてへ同一データグラムを送ります。
// 本文長を検証して種類・長さ・ACKのヘッダーを付け、有効候補へ送信します。未確定中は直近データを保存します。
void UdpTransport::SendWithAck(ClientId _destination, PACKET_TYPE _type, DELIVERY_MODE _mode, std::span<const std::uint8_t> _payload, std::uint16_t _ack)
{
    // UDP層は配送方式によらず各有効候補へ1回ずつ送信します。Reliableの通番管理と再送は上位層が担当します。
    (void)_mode;
    const auto stateIt = m_endpoints.find(_destination);
    if (m_socket == INVALID_SOCKET_HANDLE || stateIt == m_endpoints.end() || _payload.size() > PacketHeaderSerializer::MAX_PAYLOAD_SIZE)
    {
        return;
    }
    // 本文の前に共通ヘッダーを付け、1つのUDPデータグラムとして送れる連続したバイト列を作ります。
    ByteWriter writer;
    PacketHeader header{ _type, static_cast<std::uint16_t>(_payload.size()), _ack };
    if (!PacketHeaderSerializer::Write(writer, header))
    {
        return;
    }
    if (!writer.WriteBytes(_payload))
    {
        return;
    }
    // 直近の送信を1件だけ保存します。候補を試行中に次の経路が有効になれば、同じデータをUpdateで送れます。
    EndpointState& state = stateIt->second;
    state.m_lastPacket = writer.GetBuffer();
    for (const SocketEndpointKey& key : state.m_candidates.GetActiveCandidates())
    {
        const auto address = state.m_addresses.find(key);
        if (address != state.m_addresses.end())
        {
            SendPacket(address->second, state.m_lastPacket);
        }
    }
    if (state.m_candidates.GetConfirmed())
    {
        state.m_lastPacket.clear();
    }
}

// 4引数コールバックで受信します。
// ACK付き受信処理を呼び、コールバックではACK以外の4引数だけを通知します。
void UdpTransport::PollReceive(const ReceiveCallback& _callback)
{
    if (!_callback)
    {
        PollReceiveWithAck({});
        return;
    }
    PollReceiveWithAck([&_callback](ClientId _id, const NetworkEndpoint& _ep, PACKET_TYPE _type, std::span<const std::uint8_t> _data, std::uint16_t) { _callback(_id, _ep, _type, _data); });
}

// 受信を検証して候補を確定し、コールバックへ渡します。
// 件数上限までUDPを読み、長さ・経路情報を検証します。登録経路から送信元を特定して本文とACKを通知します。
void UdpTransport::PollReceiveWithAck(const ReceiveCallbackWithAck& _callback)
{
    if (m_socket == INVALID_SOCKET_HANDLE || !_callback)
    {
        return;
    }
    std::array<std::uint8_t, PacketHeaderSerializer::MAX_PAYLOAD_SIZE + PacketHeaderSerializer::HEADER_SIZE> buffer{};
    // 継続的な受信で1フレームが終わらなくならないよう、読み取り件数に上限を設けます。
    for (std::size_t readCount = 0; readCount < NetworkProtocol::MAX_DATAGRAMS_PER_POLL; ++readCount)
    {
        // fromは送信元、bufferはヘッダーを含む受信データ、controlは受信先IPなどの補助情報を受け取ります。
        sockaddr_storage from{};
#ifdef _WIN32
        WSABUF data{ static_cast<ULONG>(buffer.size()), reinterpret_cast<char*>(buffer.data()) };
        alignas(WSACMSGHDR) std::array<char, WSA_CMSG_SPACE(sizeof(IN6_PKTINFO)) + WSA_CMSG_SPACE(sizeof(IN_PKTINFO))> control{};
        WSAMSG message{};
        message.name = reinterpret_cast<sockaddr*>(&from);
        message.namelen = sizeof(from);
        message.lpBuffers = &data;
        message.dwBufferCount = 1;
        message.Control = { static_cast<ULONG>(control.size()), control.data() };
        DWORD received = 0;
        if (m_receiveMessage(m_socket, &message, &received, nullptr, nullptr) == SOCKET_OPERATION_FAILED)
        {
            const int error = GetSocketError();
            // 非ブロッキングなので、データがなければ待たずにこのフレームの受信を終了します。
            // リセット通知や大きすぎる1件は読み飛ばし、後続の正常なパケットを引き続き確認します。
            if (error == WSAEWOULDBLOCK)
            {
                break;
            }
            if (error == WSAECONNRESET || error == WSAEMSGSIZE)
            {
                continue;
            }
            break;
        }
        // 本文や補助情報が欠けたデータグラムは受理せず、ヘッダーの宣言長も実受信長と照合します。
        if ((message.dwFlags & (MSG_TRUNC | MSG_CTRUNC)) != 0)
        {
            continue;
        }
#else
        iovec data{buffer.data(), buffer.size()};
        alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(in6_pktinfo)) + CMSG_SPACE(sizeof(in_pktinfo))> control{};
        msghdr message{};
        message.msg_name = &from;
        message.msg_namelen = sizeof(from);
        message.msg_iov = &data;
        message.msg_iovlen = 1;
        message.msg_control = control.data();
        message.msg_controllen = control.size();
        const ssize_t received = recvmsg(m_socket, &message, 0);
        if (received < 0)
        {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
            {
                break;
            }
            if (errno == EINTR || errno == ECONNREFUSED || errno == EMSGSIZE)
            {
                continue;
            }
            break;
        }
        if ((message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0)
        {
            continue;
        }
#endif
        ByteReader reader(std::span<const std::uint8_t>(buffer.data(), received));
        PacketHeader header{};
        if (!PacketHeaderSerializer::Read(reader, header))
        {
            continue;
        }
        if (reader.GetRemainingSize() != header.m_payloadSize)
        {
            continue;
        }
        std::span<const std::uint8_t> payload;
        if (!reader.ReadBytes(payload, header.m_payloadSize))
        {
            continue;
        }
        NetworkEndpoint remoteEndpoint = CreateNetworkEndpoint(from);
        const bool isIpv4 = remoteEndpoint.m_ipAddress.find(':') == std::string::npos;
        // 複数のローカルIPで待ち受けるため、要求が届いたIPとインターフェースを返信経路に保存します。
#ifdef _WIN32
        for (auto* info = WSA_CMSG_FIRSTHDR(&message); info != nullptr; info = WSA_CMSG_NXTHDR(&message, info))
        {
            char localAddress[INET6_ADDRSTRLEN]{};
            if (isIpv4 && info->cmsg_level == IPPROTO_IP && info->cmsg_type == IP_PKTINFO
                && info->cmsg_len >= WSA_CMSG_LEN(sizeof(IN_PKTINFO)))
            {
                IN_PKTINFO packetInfo{};
                std::memcpy(&packetInfo, WSA_CMSG_DATA(info), sizeof(packetInfo));
                if (inet_ntop(AF_INET, &packetInfo.ipi_addr, localAddress, sizeof(localAddress)))
                {
                    remoteEndpoint.m_localIpAddress = localAddress;
                    remoteEndpoint.m_localInterfaceIndex = packetInfo.ipi_ifindex;
                }
            }
            else if (!isIpv4 && info->cmsg_level == IPPROTO_IPV6 && info->cmsg_type == IPV6_PKTINFO
                && info->cmsg_len >= WSA_CMSG_LEN(sizeof(IN6_PKTINFO)))
            {
                IN6_PKTINFO packetInfo{};
                std::memcpy(&packetInfo, WSA_CMSG_DATA(info), sizeof(packetInfo));
                if (inet_ntop(AF_INET6, &packetInfo.ipi6_addr, localAddress, sizeof(localAddress)))
                {
                    remoteEndpoint.m_localIpAddress = localAddress;
                    remoteEndpoint.m_localInterfaceIndex = packetInfo.ipi6_ifindex;
                }
            }
        }
#else
        for (cmsghdr* info = CMSG_FIRSTHDR(&message); info != nullptr; info = CMSG_NXTHDR(&message, info))
        {
            char localAddress[INET6_ADDRSTRLEN]{};
            if (isIpv4 && info->cmsg_level == IPPROTO_IP && info->cmsg_type == IP_PKTINFO
                && info->cmsg_len >= CMSG_LEN(sizeof(in_pktinfo)))
            {
                in_pktinfo packetInfo{};
                std::memcpy(&packetInfo, CMSG_DATA(info), sizeof(packetInfo));
                if (inet_ntop(AF_INET, &packetInfo.ipi_addr, localAddress, sizeof(localAddress)))
                {
                    remoteEndpoint.m_localIpAddress = localAddress;
                    remoteEndpoint.m_localInterfaceIndex = packetInfo.ipi_ifindex;
                }
            }
            else if (!isIpv4 && info->cmsg_level == IPPROTO_IPV6 && info->cmsg_type == IPV6_PKTINFO
                && info->cmsg_len >= CMSG_LEN(sizeof(in6_pktinfo)))
            {
                in6_pktinfo packetInfo{};
                std::memcpy(&packetInfo, CMSG_DATA(info), sizeof(packetInfo));
                if (inet_ntop(AF_INET6, &packetInfo.ipi6_addr, localAddress, sizeof(localAddress)))
                {
                    remoteEndpoint.m_localIpAddress = localAddress;
                    remoteEndpoint.m_localInterfaceIndex = packetInfo.ipi6_ifindex;
                }
            }
        }
#endif
        // 受信先が不明な場合は誤ったIPで返信せず、このデータグラムを破棄します。
        if (remoteEndpoint.m_localIpAddress.empty())
        {
            continue;
        }
        // 受信パケット内の申告IDではなく、登録した送信元アドレスからClientIdを逆引きします。
        // 未登録の送信元はINVALID_CLIENT_IDのまま通知し、上位層が新規Handshakeかどうかを判断します。
        const SocketEndpointKey key = CreateSocketEndpointKey(from);
        ClientId source = INVALID_CLIENT_ID;
        if (const auto owner = m_endpointClientIds.find(key); owner != m_endpointClientIds.end())
        {
            source = owner->second;
            auto state = m_endpoints.find(source);
            if (state != m_endpoints.end())
            {
                auto route = state->second.m_addresses.find(key);
                if (route != state->second.m_addresses.end() && route->second.m_localAddress.sin6_family == 0)
                {
                    (void)ApplyLocalAddress(remoteEndpoint, route->second);
                }
            }
            // Handshakeは候補探索中にも届くため、それだけでは経路を確定しません。
            // 登録済み候補から別種のパケットが届いた時点で、不要な候補と逆引きを取り除きます。
            // ここで決めるのはIP経路です。ゲームへの接続成立は上位のHandshake処理で判定します。
            if (header.m_type != PACKET_TYPE::HANDSHAKE && state != m_endpoints.end())
            {
                if (state->second.m_candidates.Confirm(key))
                {
                    RemoveReverseCandidates(source, &key);
                    for (auto address = state->second.m_addresses.begin(); address != state->second.m_addresses.end();)
                    {
                        if (!(address->first == key))
                        {
                            address = state->second.m_addresses.erase(address);
                        }
                        else
                        {
                            ++address;
                        }
                    }
                    state->second.m_lastPacket.clear();
                    m_events.push(NetworkTransportEvent{ NETWORK_TRANSPORT_EVENT_TYPE::ENDPOINT_CONFIRMED, source, CreateNetworkEndpoint(from) });
                }
            }
        }
        // payloadは次の受信で上書きされるバッファを参照します。保持する側はコールバック内でコピーします。
        _callback(source, remoteEndpoint, header.m_type, payload, header.m_reliableAck);
    }
}

// 時間経過で次候補を有効にし、直近パケットを送ります。
// 相手ごとの試行時間を進め、新しく有効になった候補にだけ保存済みの直近パケットを送ります。
void UdpTransport::Update(NetworkProtocol::ConnectionDuration _elapsed)
{
    // 新しく試す候補だけに直近データを送ります。既存候補へのReliable再送タイマーとは別の処理です。
    for (auto& [id, state] : m_endpoints)
    {
        state.m_candidates.Update(_elapsed);
        for (const SocketEndpointKey& key : state.m_candidates.TakeNewlyActivated())
        {
            if (!state.m_lastPacket.empty())
            {
                const auto address = state.m_addresses.find(key);
                if (address != state.m_addresses.end())
                {
                    SendPacket(address->second, state.m_lastPacket);
                }
            }
        }
    }
}

// 内部イベントを1件取得します。
// イベントキューの先頭を取り出して削除し、キューが空ならfalseを返します。
bool UdpTransport::PollEvent(NetworkTransportEvent& _outEvent)
{
    if (m_events.empty())
    {
        return false;
    }
    _outEvent = m_events.front();
    m_events.pop();
    return true;
}

// 確定済み単独エンドポイントを登録します。
// 既存候補を指定Endpointへ置き換え、その1件を直ちに確定済みの経路として登録します。
bool UdpTransport::RegisterEndpoint(ClientId _id, const NetworkEndpoint& _endpoint)
{
    if (!AddCandidate(_id, _endpoint, true, NetworkProtocol::ConnectionDuration::zero()))
    {
        return false;
    }
    auto& candidates = m_endpoints.at(_id).m_candidates;
    const SocketEndpointKey key = candidates.GetActiveCandidates().front();
    candidates.Confirm(key);
    return true;
}

// サーバー側の未確定候補を即時有効で追加します。
// 既存候補を置き換えず、待ち時間0の候補追加処理へ指定Endpointを渡します。
bool UdpTransport::AddEndpointCandidate(ClientId _id, const NetworkEndpoint& _endpoint)
{
    return AddCandidate(_id, _endpoint, false, NetworkProtocol::ConnectionDuration::zero());
}

// ClientIdが所有する候補をすべて解除します。
// 相手の候補状態を消し、そのClientIdへ対応する全アドレスの逆引き登録も削除します。
bool UdpTransport::UnregisterEndpoint(ClientId _id)
{
    if (m_endpoints.erase(_id) == 0)
    {
        return false;
    }
    RemoveReverseCandidates(_id, nullptr);
    return true;
}

// 現在の待受モードを返します。
// 実際に設定された待受アドレス族のモードを返します。
LISTEN_ADDRESS_MODE UdpTransport::GetListenAddressMode() const { return m_listenAddressMode; }
// IPv4ソケットへの自動フォールバック有無を返します。
// 初期化時に共用ソケットからIPv4専用へ自動退避したかを返します。
bool UdpTransport::HasIPv4Fallback() const { return m_isIpv4Fallback; }
// OSが割り当てた待受ポートを返します。
// bind後にOSから取得して保存したポート番号を返します。
std::uint16_t UdpTransport::GetBoundPort() const { return m_boundPort; }

// 文字列エンドポイントを候補集合と逆引き表へ追加します。
// アドレスと所有競合を検証し、送信経路・ClientId別候補・アドレス逆引きを登録または置換します。
bool UdpTransport::AddCandidate(ClientId _id, const NetworkEndpoint& _endpoint, bool _replace, NetworkProtocol::ConnectionDuration _delay)
{
    // IDと数値アドレスを検証し、指定があれば返信元IPを含む送信経路を組み立てます。
    if (!IsValidClientId(_id))
    {
        return false;
    }
    sockaddr_in6 address{};
    if (!CreateSocketAddress(_endpoint, address))
    {
        return false;
    }
    if (m_isIpv4Socket && !IsIpv4Mapped(address))
    {
        return false;
    }
    SocketRoute route{ address };
    if (!ApplyLocalAddress(_endpoint, route))
    {
        return false;
    }
    sockaddr_storage storage{};
    std::memcpy(&storage, &address, sizeof(address));
    const SocketEndpointKey key = CreateSocketEndpointKey(storage);
    // 同じ送信元を複数のClientIdへ割り当てると受信の逆引きが曖昧になるため、所有競合を拒否します。
    if (const auto owner = m_endpointClientIds.find(key); owner != m_endpointClientIds.end() && owner->second != _id)
    {
        return false;
    }
    if (!_replace)
    {
        const auto existing = m_endpoints.find(_id);
        if (existing != m_endpoints.end() && existing->second.m_candidates.GetConfirmed().has_value())
        {
            // 確定後の別経路はアドレス移行ではないため逆引き表へ残さない。
            if (!(*existing->second.m_candidates.GetConfirmed() == key))
            {
                return false;
            }
            if (route.m_localAddress.sin6_family != 0)
            {
                existing->second.m_addresses.insert_or_assign(key, route);
            }
            return true;
        }
    }
    // 正引きはClientId→候補群、逆引きは候補→ClientIdです。置き換え時は両方から旧経路を消します。
    if (_replace)
    {
        RemoveReverseCandidates(_id, nullptr);
        m_endpoints.erase(_id);
        m_endpoints.emplace(_id, EndpointState{ EndpointCandidateSet({ key }, _delay) });
    }
    else if (!m_endpoints.contains(_id))
    {
        m_endpoints.emplace(_id, EndpointState{ EndpointCandidateSet({ key }, _delay) });
    }
    else if (!m_endpoints.at(_id).m_candidates.AddCandidate(key))
    {
        return false;
    }
    auto [routeIt, inserted] = m_endpoints.at(_id).m_addresses.try_emplace(key, route);
    if (!inserted && route.m_localAddress.sin6_family != 0)
    {
        routeIt->second = route;
    }
    m_endpointClientIds.insert_or_assign(key, _id);
    return true;
}

// 受信時のローカル情報を、送信時に使うソケットアドレスへ変換します。
// ローカルIP指定があれば相手とのアドレス族一致を確認し、返信元IPとインターフェースを経路へ保存します。
bool UdpTransport::ApplyLocalAddress(const NetworkEndpoint& _endpoint, SocketRoute& _route) const
{
    // 接続開始前は受信経路がまだないため、ローカルIPが空でも有効です。
    // 指定がある場合だけ、送信先と同じアドレス族か検証して返信元情報を保存します。
    if (_endpoint.m_localIpAddress.empty())
    {
        return true;
    }
    sockaddr_in6 local{};
    bool validLocalAddress = false;
    {
        const NetworkEndpoint localEndpoint{ _endpoint.m_localIpAddress, 0 };
        validLocalAddress = CreateSocketAddress(localEndpoint, local);
        if (validLocalAddress)
        {
            validLocalAddress = IsIpv4Mapped(local) == IsIpv4Mapped(_route.m_remoteAddress);
        }
    }
    if (!validLocalAddress)
    {
        return false;
    }
    _route.m_localAddress = local;
    _route.m_localInterfaceIndex = _endpoint.m_localInterfaceIndex;
    return true;
}

// IPv4フォールバックも含めてデータグラムを送ります。
// 必要に応じてIPv4形式へ戻し、返信元IP未指定ならsendto、指定済みなら補助情報付きで送信します。
bool UdpTransport::SendPacket(const SocketRoute& _route, std::span<const std::uint8_t> _packet)
{
    const auto& endpoint = _route.m_remoteAddress;
    sockaddr_in ipv4{};
    sockaddr* destination = const_cast<sockaddr*>(reinterpret_cast<const sockaddr*>(&endpoint));
    int destinationSize = sizeof(endpoint);
    // IPv4専用ソケットへ送るときは、内部のmapped形式からIPv4用の宛先構造体へ戻します。
    if (m_isIpv4Socket && IsIpv4Mapped(endpoint))
    {
        ipv4.sin_family = AF_INET;
        ipv4.sin_port = endpoint.sin6_port;
        std::memcpy(&ipv4.sin_addr, reinterpret_cast<const std::uint8_t*>(&endpoint.sin6_addr) + 12, sizeof(ipv4.sin_addr));
        destination = reinterpret_cast<sockaddr*>(&ipv4);
        destinationSize = sizeof(ipv4);
    }
    // 接続開始時はOSの経路選択を使い、受信経路が分かった後は補助情報で返信元を固定します。
    if (_route.m_localAddress.sin6_family == 0)
    {
        return sendto(m_socket, reinterpret_cast<const char*>(_packet.data()), static_cast<int>(_packet.size()), 0, destination, destinationSize) != SOCKET_OPERATION_FAILED;
    }

    // 通信相手のアドレスはmessage.name、こちらの送信元IPはmessage.Controlに別々に指定します。
    // 受信したIPとは別のIPから返信すると相手の候補照合に合わないため、この区別が必要です。
#ifdef _WIN32
    WSABUF data{ static_cast<ULONG>(_packet.size()), reinterpret_cast<char*>(const_cast<std::uint8_t*>(_packet.data())) };
    alignas(WSACMSGHDR) std::array<char, WSA_CMSG_SPACE(sizeof(IN6_PKTINFO))> control{};
    WSAMSG message{};
    message.name = destination;
    message.namelen = destinationSize;
    message.lpBuffers = &data;
    message.dwBufferCount = 1;
    message.Control = { static_cast<ULONG>(control.size()), control.data() };
    auto* info = WSA_CMSG_FIRSTHDR(&message);
    // 宛先のアドレス族に合わせ、返信元IPとインターフェース番号を補助情報へ格納します。
    if (IsIpv4Mapped(endpoint))
    {
        IN_PKTINFO packetInfo{};
        std::memcpy(&packetInfo.ipi_addr, reinterpret_cast<const std::uint8_t*>(&_route.m_localAddress.sin6_addr) + 12, sizeof(packetInfo.ipi_addr));
        packetInfo.ipi_ifindex = _route.m_localInterfaceIndex;
        info->cmsg_level = IPPROTO_IP;
        info->cmsg_type = IP_PKTINFO;
        info->cmsg_len = WSA_CMSG_LEN(sizeof(packetInfo));
        message.Control.len = WSA_CMSG_SPACE(sizeof(packetInfo));
        std::memcpy(WSA_CMSG_DATA(info), &packetInfo, sizeof(packetInfo));
    }
    else
    {
        const IN6_PKTINFO packetInfo{ _route.m_localAddress.sin6_addr, _route.m_localInterfaceIndex };
        info->cmsg_level = IPPROTO_IPV6;
        info->cmsg_type = IPV6_PKTINFO;
        info->cmsg_len = WSA_CMSG_LEN(sizeof(packetInfo));
        std::memcpy(WSA_CMSG_DATA(info), &packetInfo, sizeof(packetInfo));
    }
    DWORD sent = 0;
    if (m_sendMessage(m_socket, &message, 0, &sent, nullptr, nullptr) == SOCKET_OPERATION_FAILED)
    {
        const int error = GetSocketError();
        // 同じ送信エラーの連続出力を抑え、直近のWinsockエラーだけを保持します。
        if (error != m_errorCode)
        {
            Logger::Warning("[UdpTransport] Could not send from received local address. Winsock error = " + std::to_string(error));
        }
        m_errorCode = error;
        return false;
    }
    m_errorCode = 0;
    return sent == _packet.size();
#else
    iovec data{const_cast<std::uint8_t*>(_packet.data()), _packet.size()};
    alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(in6_pktinfo)) + CMSG_SPACE(sizeof(in_pktinfo))> control{};
    msghdr message{};
    message.msg_name = destination;
    message.msg_namelen = static_cast<socklen_t>(destinationSize);
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control.data();
    message.msg_controllen = control.size();
    cmsghdr* info = CMSG_FIRSTHDR(&message);
    if (IsIpv4Mapped(endpoint))
    {
        in_pktinfo packetInfo{};
        std::memcpy(&packetInfo.ipi_spec_dst, reinterpret_cast<const std::uint8_t*>(&_route.m_localAddress.sin6_addr) + 12, sizeof(packetInfo.ipi_spec_dst));
        packetInfo.ipi_ifindex = static_cast<int>(_route.m_localInterfaceIndex);
        info->cmsg_level = IPPROTO_IP;
        info->cmsg_type = IP_PKTINFO;
        info->cmsg_len = CMSG_LEN(sizeof(packetInfo));
        message.msg_controllen = CMSG_SPACE(sizeof(packetInfo));
        std::memcpy(CMSG_DATA(info), &packetInfo, sizeof(packetInfo));
    }
    else
    {
        in6_pktinfo packetInfo{};
        packetInfo.ipi6_addr = _route.m_localAddress.sin6_addr;
        packetInfo.ipi6_ifindex = _route.m_localInterfaceIndex;
        info->cmsg_level = IPPROTO_IPV6;
        info->cmsg_type = IPV6_PKTINFO;
        info->cmsg_len = CMSG_LEN(sizeof(packetInfo));
        message.msg_controllen = CMSG_SPACE(sizeof(packetInfo));
        std::memcpy(CMSG_DATA(info), &packetInfo, sizeof(packetInfo));
    }
    const ssize_t sent = sendmsg(m_socket, &message, 0);
    if (sent < 0)
    {
        const int error = errno;
        if (error != m_errorCode)
        {
            Logger::Warning("[UdpTransport] sendmsg failed. errno = " + std::to_string(error));
        }
        m_errorCode = error;
        return false;
    }
    m_errorCode = 0;
    return static_cast<std::size_t>(sent) == _packet.size();
#endif
}

// sockaddr_in6がIPv4-mappedか判定します。
// IPv6アドレスの先頭10バイトが0、次の2バイトが0xffかを確認します。
bool UdpTransport::IsIpv4Mapped(const sockaddr_in6& _endpoint) const
{
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&_endpoint.sin6_addr);
    for (int index = 0; index < 10; ++index)
    {
        if (bytes[index] != 0)
        {
            return false;
        }
    }
    return bytes[10] == 0xff && bytes[11] == 0xff;
}

// 指定ClientIdの逆引き候補を、必要なら1つ残して消します。
// 逆引き表を走査して指定IDの登録を削除し、除外キーがあればその経路だけを残します。
void UdpTransport::RemoveReverseCandidates(ClientId _id, const SocketEndpointKey* _exceptEndpoint)
{
    for (auto it = m_endpointClientIds.begin(); it != m_endpointClientIds.end();)
    {
        if (it->second == _id && (_exceptEndpoint == nullptr || !(it->first == *_exceptEndpoint)))
        {
            it = m_endpointClientIds.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

