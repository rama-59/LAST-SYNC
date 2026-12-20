#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string>
#include <vector>
#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"
#include "12-Network/UserName.h"

// TCPにはUDPのようなパケット境界がないため、本文長を先頭に付けてメッセージを復元する。
// 整数の並びは既存Serializerと共通のbig endian。本文長には先頭の4バイトを含めない。
namespace LobbyProtocol
{
    inline constexpr std::uint32_t MAX_FRAME_BYTES = 65536;
    inline constexpr std::size_t CHAT_MAX_BYTES = 512;
    // JOINの本文は従来のまま。専用の要求IDで、対応ロビーにだけSnapshot末尾の形式別情報を要求する。
    inline constexpr std::uint32_t JOIN_WITH_QUEUE_STATUS = 0x484B5149;
    inline constexpr std::uint32_t NO_FORCE_START = 0xffffffffU;
    enum class MESSAGE : std::uint8_t
    {
        JOIN = 1,
        SNAPSHOT,
        SET_READY,
        PING,
        PONG,
        LATENCY,
        READY_RESULT,
        CHAT_SEND,
        CHAT_MESSAGE,
        MATCH_FOUND,
        BATTLE_JOIN_FAILED,
        ERROR_MESSAGE,
        BATTLE_JOIN_SUCCEEDED,
        LEAVE,
        CHAT_ACK,
        CHAT_REJECTED, // 保存していないことが確定した投稿の拒否。接続は維持する。
        MAP_MANIFEST_REQUEST,
        MAP_MANIFEST,
        MAP_CHUNK_REQUEST,
        MAP_CHUNK,
        MAP_ERROR,
        READY_MATCH, // 既存の待機試合を指定する任意要求です。
        READY_MODE, // 1..4はチーム人数、5は100人バトルロワイヤルです。
        REPLAY_MANIFEST_REQUEST,
        REPLAY_MANIFEST,
        REPLAY_CHUNK_REQUEST,
        REPLAY_CHUNK,
        REPLAY_ERROR
    };

    inline bool ParseEndpoint(const std::string& _url, std::string& _host, std::uint16_t& _port)
    {
        if (!_url.starts_with("tcp://"))
        {
            if (!_url.starts_with("tls://"))
            {
                // 接続方式を明示したTCP/TLS以外は、専用接続処理へ渡さない。
                return false;
            }
        }

        if (_url.size() > 300)
        {
            // 接続先の入力長が上限を超えるため、DNS問い合わせを開始しない。
            return false;
        }

        const auto endpoint = _url.substr(6);
        const auto colon = endpoint.rfind(':');
        if (colon == std::string::npos)
        {
            // ポートを区切るコロンがなく、接続先を確定できない。
            return false;
        }

        if (colon == 0)
        {
            // ポートの前にホスト名がなく、接続先として使用できない。
            return false;
        }

        auto host = endpoint.substr(0, colon);
        {
            bool isBracketedHost = false;
            // IPv6リテラルを囲む角括弧は区切り文字なので、接続先の文字列から外す。
            if (host.front() == '[')
            {
                if (host.back() == ']')
                {
                    isBracketedHost = true;
                }
            }
            if (isBracketedHost)
            {
                host = host.substr(1, host.size() - 2);
            }
            else if (host.find(':') != std::string::npos)
            {
                // IPv6は[アドレス]:ポートの形に限定し、コロンの解釈を曖昧にしない。
                return false;
            }
        }

        if (host.empty())
        {
            // 括弧を除いた結果も含め、空のホスト名では接続できない。
            return false;
        }

        if (!std::all_of(host.begin(), host.end(),
                         [](unsigned char _character)
                         {
                             return (_character >= 'a' && _character <= 'z') ||
                                    (_character >= 'A' && _character <= 'Z') ||
                                    (_character >= '0' && _character <= '9') || _character == '.' ||
                                    _character == '-' || _character == ':';
                         }))
        {
            // パス・空白・制御文字など、ホスト名として許可していない入力を拒否する。
            return false;
        }

        unsigned int port = 0;
        const auto portBegin = endpoint.data() + colon + 1;
        const auto portEnd = endpoint.data() + endpoint.size();
        const auto parsed = std::from_chars(portBegin, portEnd, port);
        if (parsed.ec != std::errc{})
        {
            // 数値として解析できないため、ポートや結果値を確定しない。
            return false;
        }

        if (parsed.ptr != portEnd)
        {
            // 数値の後ろに余分な文字が残っており、ポート指定全体を受理できない。
            return false;
        }

        if (port == 0)
        {
            // ポート0は接続先として使えないため拒否する。
            return false;
        }

        if (port > 65535)
        {
            // TCPポートの16bit範囲を超えるため拒否する。
            return false;
        }

        _host = std::move(host);
        _port = static_cast<std::uint16_t>(port);
        return true;
    }

    inline bool IsChatValid(const std::string& _text)
    {
        if (_text.size() > CHAT_MAX_BYTES)
        {
            // チャットのUTF-8バイト数が上限を超えるため送信しない。
            return false;
        }

        if (!UserNamePolicy::IsValidUtf8Name(_text))
        {
            // 不正UTF-8や制御文字を含む本文を表示・配信させない。
            return false;
        }

        // ASCII空白に加え、全角空白などUnicode White_Spaceだけの投稿も拒否する。
        // 判定用コピーだけから空白を除き、送信する元の本文は書き換えない。
        std::string nonWhitespace = _text;
        constexpr const char* SPACES[] = {" ",
                                          "\xC2\xA0",
                                          "\xE1\x9A\x80",
                                          "\xE2\x80\x80",
                                          "\xE2\x80\x81",
                                          "\xE2\x80\x82",
                                          "\xE2\x80\x83",
                                          "\xE2\x80\x84",
                                          "\xE2\x80\x85",
                                          "\xE2\x80\x86",
                                          "\xE2\x80\x87",
                                          "\xE2\x80\x88",
                                          "\xE2\x80\x89",
                                          "\xE2\x80\x8A",
                                          "\xE2\x80\xA8",
                                          "\xE2\x80\xA9",
                                          "\xE2\x80\xAF",
                                          "\xE2\x81\x9F",
                                          "\xE3\x80\x80"};
        for (const std::string space : SPACES)
        {
            std::size_t position;
            while ((position = nonWhitespace.find(space)) != std::string::npos)
            {
                nonWhitespace.erase(position, space.size());
            }
        }
        return !nonWhitespace.empty();
    }

    // 文字列の長さはUTF-8のバイト数。項目ごとの上限を確認済みの送信側から呼ぶ。
    inline void WriteString(ByteWriter& _writer, const std::string& _value)
    {
        _writer.WriteUInt16(static_cast<std::uint16_t>(_value.size()));
        _writer.WriteBytes({reinterpret_cast<const std::uint8_t*>(_value.data()), _value.size()});
    }
    inline bool ReadString(ByteReader& _reader, std::string& _value, std::size_t _limit)
    {
        std::uint16_t size = 0;
        std::span<const std::uint8_t> bytes;
        if (!_reader.ReadUInt16(size))
        {
            // 文字列の長さが欠けているため、本文の境界を確定できない。
            return false;
        }

        if (size > _limit)
        {
            // このフィールドに許可した長さを超えているため、本文を取り込まない。
            return false;
        }

        if (!_reader.ReadBytes(bytes, size))
        {
            // 指定された長さだけの本文がなく、不完全な文字列を公開しない。
            return false;
        }

        _value.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return _value.empty() || UserNamePolicy::IsValidUtf8Name(_value);
    }
    // 種別と要求番号を本文に付ける。要求番号で応答を送信済みの操作へ対応付ける。
    inline ByteWriter MakeMessage(MESSAGE _message, std::uint32_t _request)
    {
        ByteWriter writer;
        writer.WriteUInt8(static_cast<std::uint8_t>(_message));
        writer.WriteUInt32(_request);
        return writer;
    }
    inline std::vector<std::uint8_t> Frame(const ByteWriter& _body)
    {
        ByteWriter writer;
        writer.WriteUInt32(static_cast<std::uint32_t>(_body.GetSize()));
        writer.WriteBytes(_body.GetBuffer());
        return writer.GetBuffer();
    }

    // 分割受信した末尾だけを保持する。例: 4バイトの長さが2+2バイトに分かれても復元できる。
    // 結合受信時は完成したフレームを順に渡し、次のフレームの長さを改めて読む。
    class FrameDecoder final
    {
    public:
        template <class Consumer> bool Feed(std::span<const std::uint8_t> _bytes, Consumer _consume)
        {
            for (const auto byte : _bytes)
            {
                bytes.push_back(byte);
                if (bytes.size() == 4)
                {
                    ByteReader reader(bytes);
                    reader.ReadUInt32(expectedBodyLength);
                    if (expectedBodyLength < 5)
                    {
                        // 種別と要求IDすら収まらない本文長なので、受信を中止する。
                        return false;
                    }

                    if (expectedBodyLength > MAX_FRAME_BYTES)
                    {
                        // 本文を蓄積する前に上限を検査し、過大な確保を防ぐ。
                        return false;
                    }
                }
                if (expectedBodyLength)
                {
                    if (bytes.size() == expectedBodyLength + 4)
                    {
                        if (!_consume(std::span<const std::uint8_t>(bytes).subspan(4)))
                        {
                            // 利用側が本文を不正と判断したため、以降のフレームも処理しない。
                            return false;
                        }

                        Reset();
                    }
                }
            }
            return true;
        }
        void Reset()
        {
            bytes.clear();
            expectedBodyLength = 0;
        }

    private:
        std::vector<std::uint8_t> bytes;
        std::uint32_t expectedBodyLength = 0;
    };
} // namespace LobbyProtocol
