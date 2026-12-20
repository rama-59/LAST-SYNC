#pragma once

// WinsockとPOSIXで異なるハンドル型・エラー値・操作名を揃える。
// ソケットの生成と所有、非ブロッキング時の「今は読めない」の判定は各Transportが担当する。
#ifdef _WIN32
#include <WinSock2.h>
#include <WS2tcpip.h>
#include <MSWSock.h>
using SocketHandle = SOCKET;
using SocketLength = int;
inline constexpr SocketHandle INVALID_SOCKET_HANDLE = INVALID_SOCKET;
inline constexpr int SOCKET_OPERATION_FAILED = SOCKET_ERROR;
// 失敗したソケット操作の直後に呼び、同じスレッドのWinsockエラーを取得する。
inline int GetSocketError() { return WSAGetLastError(); }
inline void CloseSocket(SocketHandle _socket) { closesocket(_socket); }
inline bool SetSocketNonBlocking(SocketHandle _socket)
{
    u_long enabled = 1;
    return ioctlsocket(_socket, FIONBIO, &enabled) == 0;
}
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
using SocketHandle = int;
using SocketLength = socklen_t;
inline constexpr SocketHandle INVALID_SOCKET_HANDLE = -1;
inline constexpr int SOCKET_OPERATION_FAILED = -1;
// POSIXでは失敗時の理由をerrnoから取得する。別のシステム呼び出しより先に読む。
inline int GetSocketError() { return errno; }
inline void CloseSocket(SocketHandle _socket) { close(_socket); }
inline bool SetSocketNonBlocking(SocketHandle _socket)
{
    // 既存のファイル状態フラグを維持したまま、ノンブロッキング指定だけを加える。
    const int flags = fcntl(_socket, F_GETFL, 0);
    if (flags < 0)
    {
        return false;
    }
    return fcntl(_socket, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif
