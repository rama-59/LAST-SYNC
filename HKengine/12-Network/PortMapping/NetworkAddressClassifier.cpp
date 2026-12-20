// 【外側IPv4の表示用分類】
// ルーターが返したIPv4を分類し、LAN用や通信事業者の共有アドレスなら外部公開の注意表示に使います。
// 文字列の解析に失敗した場合はInvalidです。判定していない特別用途の範囲もあるため、
// Globalという戻り値だけを公開可否や信頼性の判定に使わないでください。

#include "NetworkAddressClassifier.h"

#include <charconv>

namespace
{
    // IPv4 文字列を4オクテットへ変換します。
    // DNS解決や省略表記を受け付けず、4つの十進オクテットを最後まで読み切れるか検証します。
    bool ParseIPv4(std::string_view _text, std::array<std::uint8_t, 4>& _address) noexcept
    {
        for (std::size_t index = 0; index < _address.size(); ++index)
        {
            // ドット区切りで1オクテットずつ読み、数字以外や0～255の範囲外を拒否します。
            const std::size_t end = _text.find('.', 0);
            const std::string_view part = _text.substr(0, end);
            unsigned int value = 0;
            const auto result = std::from_chars(part.data(), part.data() + part.size(), value);
            if (part.empty() || result.ec != std::errc{} || result.ptr != part.data() + part.size() || value > 255)
            {
                return false;
            }
            _address[index] = static_cast<std::uint8_t>(value);
            // 最後は後続の区切りがないこと、それ以前は次の区切りがあることを確認します。
            if (index + 1 == _address.size())
            {
                return end == std::string_view::npos;
            }
            if (end == std::string_view::npos)
            {
                return false;
            }
            _text.remove_prefix(end + 1);
        }
        return false;
    }
}

// 表示上の分類に使う簡易判定です。Globalでも外部からの到達性やポート開放成功は保証しません。
// 先頭オクテットを比較して予約・プライベート・共有・ループバック・リンクローカルを分類します。
NETWORK_ADDRESS_CLASS NetworkAddressClassifier::Classify(const std::array<std::uint8_t, 4>& _address) noexcept
{
    if (_address[0] == 0 || _address[0] >= 224)
    {
        return NETWORK_ADDRESS_CLASS::RESERVED;
    }
    if (_address[0] == 10 || (_address[0] == 172 && _address[1] >= 16 && _address[1] <= 31)
        || (_address[0] == 192 && _address[1] == 168))
    {
        return NETWORK_ADDRESS_CLASS::PRIVATE;
    }
    // 100.64.0.0/10は通信事業者側の共有アドレス領域として、LAN内のPrivateとは区別します。
    if (_address[0] == 100 && _address[1] >= 64 && _address[1] <= 127)
    {
        return NETWORK_ADDRESS_CLASS::CARRIER_GRADE_NAT;
    }
    if (_address[0] == 127)
    {
        return NETWORK_ADDRESS_CLASS::LOOPBACK;
    }
    if (_address[0] == 169 && _address[1] == 254)
    {
        return NETWORK_ADDRESS_CLASS::LINK_LOCAL;
    }
    return NETWORK_ADDRESS_CLASS::GLOBAL;
}

// IPv4 文字列を表示用のアドレス種別に分類します。
// 4オクテットに解析して数値版で判定し、形式が不正なら Invalid を返します。
NETWORK_ADDRESS_CLASS NetworkAddressClassifier::Classify(std::string_view _address) noexcept
{
    std::array<std::uint8_t, 4> parsed{};
    if (ParseIPv4(_address, parsed))
    {
        return Classify(parsed);
    }
    return NETWORK_ADDRESS_CLASS::INVALID;
}

// 非グローバルまたは不正な分類か確認します。
// 渡された分類が Global 以外なら true を返します。
bool NetworkAddressClassifier::IsNonGlobal(NETWORK_ADDRESS_CLASS _address) noexcept
{
    return _address != NETWORK_ADDRESS_CLASS::GLOBAL;
}
