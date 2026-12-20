// 【通信しないTransport】
// 呼び出し側がINetworkTransportを使う形を保ったまま、送信・受信を何も行わない実装です。
// 接続先を保持しないため、登録・候補追加・解除はfalseを返します。
// (void)引数は意図的に使わないことを示します。送信成功や疑似受信を通知する処理はありません。

#include "NullTransport.h"

// 通信を行わない送信処理です。
// 渡された宛先・種類・本文を使用せず、そのまま終了します。
void NullTransport::Send(ClientId _destination, PACKET_TYPE _packetType, DELIVERY_MODE _mode, std::span<const std::uint8_t> _payload)
{
    (void)_destination;
    (void)_packetType;
    (void)_mode;
    (void)_payload;
}

// 通信先の登録要求を受ける関数
// 通信先を保持しないため、引数を使用せず常にfalseを返します。
bool NullTransport::RegisterEndpoint(ClientId _clientId, const NetworkEndpoint& _endpoint)
{
    (void)_clientId;
    (void)_endpoint;
    return false;
}

// 通信先候補の追加要求を受ける関数
// 候補を保存する処理は行わず、常にfalseを返します。
bool NullTransport::AddEndpointCandidate(ClientId _clientId, const NetworkEndpoint& _endpoint)
{
    (void)_clientId;
    (void)_endpoint;
    return false;
}

// 通信先の解除要求を受ける関数
// 登録情報を持たないため、指定IDによらずfalseを返します。
bool NullTransport::UnregisterEndpoint(ClientId _clientId)
{
    (void)_clientId;
    return false;
}

// 通信を行わない受信処理です。
// 受信データを生成せず、渡されたコールバックも呼び出しません。
void NullTransport::PollReceive(const ReceiveCallback& _callback)
{
    (void)_callback;
}
