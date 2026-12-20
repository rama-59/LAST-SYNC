#include "UpnpPortMapper.h"
#include "LocalAddressQuery.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <winhttp.h>
#include <xmllite.h>
#include <shlwapi.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cctype>
#include <memory>
#include <string>
#include <vector>

#pragma comment(lib, "Iphlpapi.lib")
#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Winhttp.lib")
#pragma comment(lib, "Xmllite.lib")
#pragma comment(lib, "Shlwapi.lib")
#pragma comment(lib, "Ole32.lib")

namespace
{
    constexpr std::size_t MAX_XML_BYTES = 256 * 1024;
    constexpr std::size_t MAX_HTTP_BYTES = 256 * 1024;
    constexpr std::size_t MAX_SSDP_BYTES = 4096;
    constexpr std::string_view SOAP_NS = "http://schemas.xmlsoap.org/soap/envelope/";
    constexpr std::string_view DEVICE_NS = "urn:schemas-upnp-org:device-1-0";
    constexpr std::string_view ERROR_NS = "urn:schemas-upnp-org:control-1-0";

    /** @brief ASCII 名を小文字へ変換します。 @param[in] _value 入力です。 @return 小文字文字列です。 */
    // 入力を複製し、各文字に tolower を適用します。
    std::string Lower(std::string_view _value)
    {
        std::string result(_value);
        std::transform(result.begin(), result.end(), result.begin(), [](unsigned char _c) { return static_cast<char>(std::tolower(_c)); });
        return result;
    }

    /** @brief 前後の XML 空白を除きます。 @param[in] _value 入力です。 @return 整形後文字列です。 */
    // 両端の空白・タブ・改行を除いた部分を返し、空白だけなら空文字列にします。
    std::string Trim(std::string_view _value)
    {
        const auto begin = _value.find_first_not_of(" \t\r\n");
        if (begin == _value.npos)
        {
            return {};
        }
        return std::string(_value.substr(begin, _value.find_last_not_of(" \t\r\n") - begin + 1));
    }

    /** @brief UTF-16 を UTF-8 に変換します。 @param[in] _value 入力です。 @return UTF-8 文字列です。 */
    // 必要サイズを求めてUTF-8へ変換し、末尾の終端文字を除きます。失敗時は空文字列を返します。
    std::string Utf8(const wchar_t* _value)
    {
        if (!_value)
        {
            return {};
        }
        const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, _value, -1, nullptr, 0, nullptr, nullptr);
        if (count <= 0)
        {
            return {};
        }
        std::string result(static_cast<std::size_t>(count), '\0');
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, _value, -1, result.data(), count, nullptr, nullptr))
        {
            return {};
        }
        result.pop_back();
        return result;
    }

    /** @brief UTF-8 を UTF-16 に変換します。 @param[in] _value 入力です。 @return UTF-16 文字列です。 */
    // UTF-8を検証して必要長を確保し、UTF-16に変換します。失敗時は空文字列を返します。
    std::wstring Wide(std::string_view _value)
    {
        if (_value.empty())
        {
            return {};
        }
        const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, _value.data(), static_cast<int>(_value.size()), nullptr, 0);
        if (count <= 0)
        {
            return {};
        }
        std::wstring result(static_cast<std::size_t>(count), L'\0');
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, _value.data(), static_cast<int>(_value.size()), result.data(), count))
        {
            return {};
        }
        return result;
    }

    /** @brief URL を IPv4 ホストとパスへ分解します。 @param[in] _url 入力 URL です。 @param[out] _host 数値 IPv4 です。 @param[out] _port TCP ポートです。 @param[out] _path 要求パスです。 @return 安全な構文なら true です。 */
    // HTTP・数値IPv4・ポート範囲と禁止文字を確認し、ホスト・ポート・要求パスへ分離します。
    bool SplitUrl(std::string_view _url, std::string& _host, unsigned& _port, std::string& _path)
    {
        if (_url.size() > 2048 || _url.substr(0, 7) != "http://")
        {
            return false;
        }
        for (unsigned char c : _url)
        {
            if (c < 0x21 || c > 0x7e || c == '\\' || c == '#' || c == '@')
            {
                return false;
            }
        }
        // ホスト部分と要求パスを分け、認証情報や名前解決を含まない数値IPv4だけを許可します。
        auto end = _url.find_first_of("/?", 7);
        if (end == _url.npos)
        {
            end = _url.size();
        }
        const auto authority = _url.substr(7, end - 7);
        const auto colon = authority.find(':');
        if (colon != authority.npos && authority.find(':', colon + 1) != authority.npos)
        {
            return false;
        }
        _host = std::string(authority.substr(0, colon));
        in_addr address{};
        if (inet_pton(AF_INET, _host.c_str(), &address) != 1)
        {
            return false;
        }
        const unsigned firstOctet = ntohl(address.S_un.S_addr) >> 24;
        if (firstOctet == 0 || firstOctet == 127 || firstOctet >= 224)
        {
            return false;
        }
        // ポート省略時はHTTPの標準値を使い、明示値は文字列全体と有効範囲を検証します。
        _port = 80;
        if (colon != authority.npos)
        {
            const auto digits = authority.substr(colon + 1);
            unsigned parsed = 0;
            const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), parsed);
            if (digits.empty() || result.ec != std::errc{} || result.ptr != digits.data() + digits.size() || parsed == 0 || parsed > 65535)
            {
                return false;
            }
            _port = parsed;
        }
        if (end == _url.size())
        {
            _path = "/";
        }
        else
        {
            _path = std::string(_url.substr(end));
        }
        if (_path.front() == '?')
        {
            _path.insert(_path.begin(), '/');
        }
        return true;
    }

    /** @brief 基準 URL から相対 URL を解決します。 @param[in] _base 基準です。 @param[in] _relative 相対 URL です。 @return 解決した URL です。 */
    // URL長を制限して UrlCombineA で結合し、解決に失敗した場合は空文字列を返します。
    std::string CombineUrl(std::string_view _base, std::string_view _relative)
    {
        if (_base.size() > 2048 || _relative.size() > 2048)
        {
            return {};
        }
        std::array<char, 4096> buffer{};
        DWORD length = static_cast<DWORD>(buffer.size());
        const std::string baseCopy(_base), relativeCopy(_relative);
        if (FAILED(UrlCombineA(baseCopy.c_str(), relativeCopy.c_str(), buffer.data(), &length, 0)))
        {
            return {};
        }
        return std::string(buffer.data());
    }

    /** @brief XML で使う特別文字を実体参照へ変換します。 @param[in] _value 値です。 @return エスケープ後です。 */
    // アンパサンド・山括弧・引用符をXML実体参照へ置き換えます。
    std::string EscapeXml(std::string_view _value)
    {
        std::string result;
        for (char c : _value)
        {
            switch (c)
            {
            case '&':
                result += "&amp;";
                break;
            case '<':
                result += "&lt;";
                break;
            case '>':
                result += "&gt;";
                break;
            case '"':
                result += "&quot;";
                break;
            case '\'':
                result += "&apos;";
                break;
            default: result += c;
            }
        }
        return result;
    }

    struct XmlNode
    {
        std::string m_name, m_ns, m_text;
        std::vector<std::unique_ptr<XmlNode>> m_children;
    };

    /** @brief DTD 禁止の XmlLite で有限サイズの XML を読みます。 @param[in] _xml XML 入力です。 @param[out] _root ルートです。 @return 正常なら true です。 */
    // サイズ・要素数・深さを制限し、名前空間と文字列を持つツリーを構築します。不正XMLは拒否します。
    bool ParseXml(std::string_view _xml, std::unique_ptr<XmlNode>& _root)
    {
        if (_xml.empty() || _xml.size() > MAX_XML_BYTES)
        {
            return false;
        }
        // 受信XMLをCOMストリームへコピーします。ストリーム作成後は解放時にメモリも破棄されます。
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, _xml.size());
        if (!memory)
        {
            return false;
        }
        void* bytes = GlobalLock(memory);
        if (!bytes)
        {
            GlobalFree(memory);
            return false;
        }
        memcpy(bytes, _xml.data(), _xml.size());
        GlobalUnlock(memory);
        IStream* stream = nullptr;
        if (FAILED(CreateStreamOnHGlobal(memory, TRUE, &stream)))
        {
            GlobalFree(memory);
            return false;
        }
        ULARGE_INTEGER exactSize{};
        exactSize.QuadPart = _xml.size();
        LARGE_INTEGER start{};
        if (FAILED(stream->SetSize(exactSize)))
        {
            stream->Release();
            return false;
        }
        if (FAILED(stream->Seek(start, STREAM_SEEK_SET, nullptr)))
        {
            stream->Release();
            return false;
        }
        // 外部定義を取り込まないようDTDを禁止し、ストリームを逐次解析するリーダーを用意します。
        IXmlReader* reader = nullptr;
        if (FAILED(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(&reader), nullptr)))
        {
            stream->Release();
            return false;
        }
        bool valid = SUCCEEDED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit));
        if (valid)
        {
            valid = SUCCEEDED(reader->SetInput(stream));
        }
        std::vector<XmlNode*> stack;
        std::size_t nodes = 0;
        XmlNodeType type{};
        HRESULT result = E_FAIL;
        while (valid)
        {
            result = reader->Read(&type);
            if (result != S_OK)
            {
                break;
            }
            if (type == XmlNodeType_Element)
            {
                // 要素数と入れ子の深さを制限し、親スタックを使って子要素をツリーへ接続します。
                const wchar_t *name = nullptr, *ns = nullptr;
                valid = SUCCEEDED(reader->GetLocalName(&name, nullptr));
                if (valid)
                {
                    valid = SUCCEEDED(reader->GetNamespaceUri(&ns, nullptr));
                }
                if (valid)
                {
                    // 名前の取得が両方成功した要素だけを数え、元の短絡評価と同じ位置で上限を確認します。
                    ++nodes;
                    valid = nodes <= 2048 && stack.size() < 32;
                }
                if (!valid)
                {
                    break;
                }
                auto node = std::make_unique<XmlNode>();
                node->m_name = Utf8(name);
                node->m_ns = Utf8(ns);
                XmlNode* current = node.get();
                if (stack.empty())
                {
                    // 文書のルートは一つだけなので、二つ目が現れたら受理しません。
                    if (_root)
                    {
                        valid = false;
                        break;
                    }
                    _root = std::move(node);
                }
                else
                {
                    stack.back()->m_children.push_back(std::move(node));
                }
                if (!reader->IsEmptyElement())
                {
                    stack.push_back(current);
                }
            }
            else if (type == XmlNodeType_EndElement)
            {
                if (stack.empty())
                {
                    valid = false;
                    break;
                }
                stack.pop_back();
            }
            else if (type == XmlNodeType_Text || type == XmlNodeType_CDATA || type == XmlNodeType_Whitespace)
            {
                // 文字列は現在の要素へ追記します。ルート外の空白以外の文字や過大な本文は拒否します。
                const wchar_t* value = nullptr;
                if (FAILED(reader->GetValue(&value, nullptr)))
                {
                    valid = false;
                    break;
                }
                if (stack.empty())
                {
                    if (!Trim(Utf8(value)).empty())
                    {
                        valid = false;
                    }
                    continue;
                }
                stack.back()->m_text += Utf8(value);
                if (stack.back()->m_text.size() > MAX_XML_BYTES)
                {
                    valid = false;
                    break;
                }
            }
            else if (type == XmlNodeType_DocumentType)
            {
                valid = false;
                break;
            }
        }
        // 解析用リソースを解放し、文書末尾まで読み切って全要素が閉じた場合だけ受理します。
        reader->Release();
        stream->Release();
        return valid && result == S_FALSE && _root && stack.empty();
    }

    /** @brief 直下の名前空間付き要素を探します。 @param[in] _parent 親です。 @param[in] _name 局所名です。 @param[in] _ns 名前空間です。 @return 対象要素です。 */
    // 親の直下を走査して名前と名前空間が一致する要素を返し、未発見なら nullptr にします。
    const XmlNode* Child(const XmlNode* _parent, std::string_view _name, std::string_view _ns)
    {
        if (!_parent)
        {
            return nullptr;
        }
        for (const auto& item : _parent->m_children)
        {
            if (item->m_name == _name && item->m_ns == _ns)
            {
                return item.get();
            }
        }
        return nullptr;
    }

    /** @brief 直下の要素の値を探します。 @param[in] _parent 親です。 @param[in] _name 局所名です。 @param[in] _ns 名前空間です。 @return 値です。 */
    // 指定要素が葉なら前後の空白を除いた文字列を返し、それ以外は空文字列にします。
    std::string ChildText(const XmlNode* _parent, std::string_view _name, std::string_view _ns)
    {
        const auto* child = Child(_parent, _name, _ns);
        if (child && child->m_children.empty())
        {
            return Trim(child->m_text);
        }
        return std::string{};
    }

    /** @brief 子孫の WAN 接続サービスを収集します。 @param[in] _node 現在要素です。 @param[in] _base URL 基準です。 @param[in] _gateway ゲートウェイです。 @param[out] _result 候補です。 */
    // 対応WANサービスの制御URLを解決し、同じゲートウェイに向く候補を最大12件まで集めます。
    void CollectServices(const XmlNode* _node, std::string_view _base, std::string_view _gateway, std::vector<UpnpProtocol::Service>& _result)
    {
        if (!_node || _result.size() >= 12)
        {
            return;
        }
        if (_node->m_name == "service" && _node->m_ns == DEVICE_NS)
        {
            const auto type = ChildText(_node, "serviceType", DEVICE_NS);
            const auto control = ChildText(_node, "controlURL", DEVICE_NS);
            // サービス名と対応バージョンを確認し、ポート転送を扱えるWANサービスだけに絞ります。
            std::size_t prefixLength = 0;
            if (type.rfind(':') != type.npos)
            {
                prefixLength = type.rfind(':') + 1;
            }
            const auto prefix = type.substr(0, prefixLength);
            const auto version = type.substr(prefix.size());
            if ((prefix == "urn:schemas-upnp-org:service:WANIPConnection:" || prefix == "urn:schemas-upnp-org:service:WANPPPConnection:")
                && (version == "1" || version == "2" || version == "3") && !control.empty())
            {
                // 相対的な制御URLを絶対URLにし、探索元ゲートウェイ以外への通信を除外します。
                const auto url = CombineUrl(_base, control);
                if (UpnpProtocol::IsGatewayUrl(url, _gateway))
                {
                    _result.push_back({ type, url });
                }
            }
        }
        // 埋め込みデバイスのサービスも見つけるため、子要素を再帰的に調べます。
        for (const auto& child : _node->m_children)
        {
            CollectServices(child.get(), _base, _gateway, _result);
        }
    }

    /** @brief 名前付き結果値を一つ取り出します。 @param[in] _values SOAP 値です。 @param[in] _name 名前です。 @return 単一値です。 */
    // 名前が一致する値を探し、欠落または重複している場合は nullopt を返します。
    std::optional<std::string> Value(const std::vector<std::pair<std::string, std::string>>& _values, std::string_view _name)
    {
        std::optional<std::string> result;
        for (const auto& [key, value] : _values)
        {
            if (key == _name)
            {
                // 同じ項目が二つある応答は、どちらを採るか決めずに拒否します。
                if (result)
                {
                    return std::nullopt;
                }
                result = value;
            }
        }
        return result;
    }

    /** @brief 十進数ポートを検証します。 @param[in] _text 入力です。 @param[out] _port ポートです。 @return 正常なら true です。 */
    // 文字列全体を十進整数として読み、1～65535なら16ビットポートに変換します。
    bool Port(std::string_view _text, std::uint16_t& _port)
    {
        unsigned value = 0;
        const auto parsed = std::from_chars(_text.data(), _text.data() + _text.size(), value);
        if (_text.empty() || parsed.ec != std::errc{} || parsed.ptr != _text.data() + _text.size() || value == 0 || value > 65535)
        {
            return false;
        }
        _port = static_cast<std::uint16_t>(value);
        return true;
    }

    /** @brief UPnP 真偽値を検証します。 @param[in] _text 入力です。 @param[out] _enabled 真偽です。 @return 有効な表記なら true です。 */
    // 1・true・yes と 0・false・no を判定し、対応しない表記は失敗にします。
    bool Boolean(std::string_view _text, bool& _enabled)
    {
        if (_text == "1" || _text == "true" || _text == "yes")
        {
            _enabled = true;
            return true;
        }
        if (_text == "0" || _text == "false" || _text == "no")
        {
            _enabled = false;
            return true;
        }
        return false;
    }

    /** @brief HTTP ハンドルを自動で閉じます。 */
    // 有効なハンドルだけを WinHttpCloseHandle へ渡します。
    struct HttpCloser
    {
        void operator()(void* _handle) const
        {
            if (_handle)
            {
                WinHttpCloseHandle(_handle);
            }
        }
    };
    using HttpHandle = std::unique_ptr<void, HttpCloser>;

    /** @brief ゲートウェイへ直接 HTTP 要求を送ります。 @param[in] _url 同一ゲートウェイ URL です。 @param[in] _gateway 許可されたゲートウェイです。 @param[in] _action 空なら GET、それ以外 SOAP 操作です。 @param[in] _serviceType SOAP サービスです。 @param[in] _body 要求内容です。 @param[out] _response HTTP 応答です。 @param[out] _error エラーです。 @return 通信成功なら true です。 */
    // 同一ゲートウェイへ GET または SOAP POST を送り、リダイレクトを禁止して時間・サイズ上限付きで応答を読みます。
    bool Request(std::string_view _url, std::string_view _gateway, std::string_view _action, std::string_view _serviceType, std::string_view _body, UpnpProtocol::HttpResponse& _response, std::string& _error)
    {
        if (!UpnpProtocol::IsGatewayUrl(_url, _gateway) || _body.size() > 8192)
        {
            _error = "UPnP URL または要求サイズが不正です。";
            return false;
        }
        std::string host;
        std::string path;
        unsigned port = 0;
        if (!SplitUrl(_url, host, port, path))
        {
            _error = "UPnP URL が不正です。";
            return false;
        }
        const auto wideHost = Wide(host), widePath = Wide(path);
        if (wideHost.empty() || widePath.empty())
        {
            _error = "UPnP URL の文字コードが不正です。";
            return false;
        }
        // プロキシを経由せずゲートウェイへ接続し、接続・送受信にタイムアウトを設定します。
        HttpHandle session(WinHttpOpen(L"HKFrameWorkV2-UPnP/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session)
        {
            _error = "WinHTTP 初期化に失敗しました。";
            return false;
        }
        WinHttpSetTimeouts(session.get(), 1500, 1500, 3000, 3000);
        HttpHandle connection(WinHttpConnect(session.get(), wideHost.c_str(), static_cast<INTERNET_PORT>(port), 0));
        if (!connection)
        {
            _error = "ゲートウェイへの接続に失敗しました。";
            return false;
        }
        const wchar_t* method = L"POST";
        if (_action.empty())
        {
            method = L"GET";
        }
        HttpHandle request(WinHttpOpenRequest(connection.get(), method, widePath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
        if (!request)
        {
            _error = "UPnP HTTP 要求の生成に失敗しました。";
            return false;
        }
        // 別ホストへ誘導されないよう、検証済みURLからのHTTPリダイレクトを禁止します。
        DWORD disabled = WINHTTP_DISABLE_REDIRECTS;
        if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)))
        {
            _error = "HTTP リダイレクトを無効化できません。";
            return false;
        }
        // SOAP操作時だけ、操作名を含むSOAPActionとXMLのContent-Typeを付けます。
        if (!_action.empty())
        {
            const std::string soapAction = "\"" + std::string(_serviceType) + "#" + std::string(_action) + "\"";
            const std::wstring headers = L"Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: " + Wide(soapAction) + L"\r\n";
            if (!WinHttpAddRequestHeaders(request.get(), headers.c_str(), static_cast<DWORD>(-1L), WINHTTP_ADDREQ_FLAG_ADD))
            {
                _error = "SOAP ヘッダーの追加に失敗しました。";
                return false;
            }
        }
        void* requestData = WINHTTP_NO_REQUEST_DATA;
        if (!_body.empty())
        {
            requestData = const_cast<char*>(_body.data());
        }
        bool requestSucceeded = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, requestData, static_cast<DWORD>(_body.size()), static_cast<DWORD>(_body.size()), 0) != FALSE;
        if (requestSucceeded)
        {
            requestSucceeded = WinHttpReceiveResponse(request.get(), nullptr) != FALSE;
        }
        if (!requestSucceeded)
        {
            _error = "ゲートウェイ HTTP 通信に失敗しました。";
            return false;
        }
        // HTTP状態は本文と一緒に返し、SOAP側で成功応答とエラー応答を判別できるようにします。
        DWORD status = 0, size = sizeof(status);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        {
            _error = "HTTP 状態を取得できません。";
            return false;
        }
        _response.m_status = status;
        _response.m_body.clear();
        std::array<char, 4096> buffer{};
        // 本文を分割して読みます。読み取り全体の期限と合計サイズを制限します。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;)
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                _error = "HTTP 本文の読み取りが時間切れです。";
                return false;
            }
            DWORD read = 0;
            if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read))
            {
                _error = "HTTP 本文を読み取れません。";
                return false;
            }
            if (read == 0)
            {
                break;
            }
            if (_response.m_body.size() + read > MAX_HTTP_BYTES)
            {
                _error = "HTTP 本文が上限を超えました。";
                return false;
            }
            _response.m_body.append(buffer.data(), read);
        }
        return true;
    }

    /** @brief SSDP 応答の Location ヘッダーを取り出します。 @param[in] _packet 応答です。 @return URL です。 */
    // 成功応答とサイズを確認してヘッダーを走査し、Location の前後空白を除いて返します。
    std::string Location(std::string_view _packet)
    {
        if (_packet.size() > MAX_SSDP_BYTES || Lower(_packet.substr(0, 12)).find("http/1.1 200") != 0)
        {
            return {};
        }
        // CRLFごとにヘッダーを読み、名前の大小文字に依存せず機器記述URLを探します。
        while (!_packet.empty())
        {
            const auto end = _packet.find("\r\n");
            if (end == _packet.npos)
            {
                break;
            }
            const auto line = _packet.substr(0, end);
            _packet.remove_prefix(end + 2);
            const auto colon = line.find(':');
            if (colon != line.npos && Lower(line.substr(0, colon)) == "location")
            {
                return Trim(line.substr(colon + 1));
            }
        }
        return {};
    }

    /** @brief 選択された IPv4 の既定ゲートウェイを取得します。 @param[in] _local ローカル IPv4 です。 @return ゲートウェイです。 */
    // 指定IPv4からの最適経路をOSへ問い合わせ、次ホップをIPv4文字列として返します。
    std::optional<std::string> DefaultGateway(std::string_view _local)
    {
        const std::string localCopy(_local);
        in_addr localAddress{}, destination{};
        if (inet_pton(AF_INET, localCopy.c_str(), &localAddress) != 1)
        {
            return std::nullopt;
        }
        if (inet_pton(AF_INET, "192.0.2.1", &destination) != 1)
        {
            return std::nullopt;
        }
        // 指定ローカルIPv4からの経路を照会し、ルーターに相当する次ホップを取得します。
        MIB_IPFORWARDROW route{};
        if (GetBestRoute(destination.S_un.S_addr, localAddress.S_un.S_addr, &route) != NO_ERROR)
        {
            return std::nullopt;
        }
        if (route.dwForwardNextHop == 0)
        {
            return std::nullopt;
        }
        in_addr gateway{};
        gateway.S_un.S_addr = route.dwForwardNextHop;
        char buffer[INET_ADDRSTRLEN]{};
        if (!inet_ntop(AF_INET, &gateway, buffer, sizeof(buffer)))
        {
            return std::nullopt;
        }
        return std::string(buffer);
    }

    /** @brief ローカル IPv4 から IGD を SSDP 探索します。 @param[in] _local 経路選択 IPv4 です。 @param[in] _gateway 既定ゲートウェイです。 @return 機器記述 URL です。 */
    // 指定IPv4から探索パケットを送り、既定ゲートウェイの応答だけから重複しない記述URLを集めます。
    std::vector<std::string> Discover(std::string_view _local, std::string_view _gateway)
    {
        std::vector<std::string> locations;
        SOCKET socketHandle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (socketHandle == INVALID_SOCKET)
        {
            return locations;
        }
        // 探索に使うローカルIPとマルチキャスト送信インターフェースを同じ経路に固定します。
        sockaddr_in source{};
        source.sin_family = AF_INET;
        source.sin_port = 0;
        const std::string localCopy(_local);
        if (inet_pton(AF_INET, localCopy.c_str(), &source.sin_addr) != 1)
        {
            closesocket(socketHandle);
            return locations;
        }
        if (bind(socketHandle, reinterpret_cast<sockaddr*>(&source), sizeof(source)) == SOCKET_ERROR)
        {
            closesocket(socketHandle);
            return locations;
        }
        if (setsockopt(socketHandle, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&source.sin_addr), sizeof(source.sin_addr)) == SOCKET_ERROR)
        {
            closesocket(socketHandle);
            return locations;
        }
        // SSDPのマルチキャスト宛先へIGD探索要求を1回送り、ルーターからの応答を待ちます。
        sockaddr_in multicast{};
        multicast.sin_family = AF_INET;
        multicast.sin_port = htons(1900);
        inet_pton(AF_INET, "239.255.255.250", &multicast.sin_addr);
        constexpr char query[] = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n";
        if (sendto(socketHandle, query, sizeof(query) - 1, 0, reinterpret_cast<const sockaddr*>(&multicast), sizeof(multicast)) == SOCKET_ERROR)
        {
            closesocket(socketHandle);
            return locations;
        }
        // 探索を2秒・最大8候補に制限し、短い受信待機を繰り返します。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (locations.size() < 8 && std::chrono::steady_clock::now() < deadline)
        {
            fd_set sockets;
            FD_ZERO(&sockets);
            FD_SET(socketHandle, &sockets);
            timeval timeout{};
            timeout.tv_usec = 200000;
            if (select(0, &sockets, nullptr, nullptr, &timeout) <= 0)
            {
                continue;
            }
            std::array<char, MAX_SSDP_BYTES + 1> packet{};
            sockaddr_in sender{};
            int senderLength = sizeof(sender);
            const int count = recvfrom(socketHandle, packet.data(), static_cast<int>(packet.size()), 0, reinterpret_cast<sockaddr*>(&sender), &senderLength);
            if (count <= 0 || count > MAX_SSDP_BYTES)
            {
                continue;
            }
            // 既定ゲートウェイから届いた応答だけを採用し、URLの向き先と重複も確認します。
            char senderText[INET_ADDRSTRLEN]{};
            if (!inet_ntop(AF_INET, &sender.sin_addr, senderText, sizeof(senderText)))
            {
                continue;
            }
            if (_gateway != senderText)
            {
                continue;
            }
            const auto location = Location({ packet.data(), static_cast<std::size_t>(count) });
            if (UpnpProtocol::IsGatewayUrl(location, _gateway) && std::find(locations.begin(), locations.end(), location) == locations.end())
            {
                locations.push_back(location);
            }
        }
        closesocket(socketHandle);
        return locations;
    }
}

/** @brief URL が数値の既定ゲートウェイを指すか検証します。 */
// URLを検証・分解し、抽出した数値IPv4が許可したゲートウェイと一致するか返します。
bool UpnpProtocol::IsGatewayUrl(std::string_view _url, std::string_view _gateway)
{
    std::string host;
    std::string path;
    unsigned port = 0;
    if (!SplitUrl(_url, host, port, path))
    {
        return false;
    }
    return host == _gateway;
}

/** @brief 名前空間付き機器記述から WAN サービスを読みます。 */
// 記述URL・名前空間・URLBaseを検証し、同一ゲートウェイ内のWAN制御サービスを列挙します。
bool UpnpProtocol::ParseDescription(std::string_view _xml, std::string_view _descriptionUrl, std::string_view _gateway, std::vector<Service>& _services, std::string& _error)
{
    _services.clear();
    if (!IsGatewayUrl(_descriptionUrl, _gateway))
    {
        _error = "機器記述 URL が既定ゲートウェイ外です。";
        return false;
    }
    std::unique_ptr<XmlNode> root;
    const bool parsed = ParseXml(_xml, root);
    if (!parsed || root->m_name != "root" || root->m_ns != DEVICE_NS)
    {
        _error = "機器記述 XML が不正です。";
        return false;
    }
    // 記述内にURLBaseがあれば相対URLの基準を更新し、同じゲートウェイ内か再検証します。
    std::string base(_descriptionUrl);
    const auto urlBase = ChildText(root.get(), "URLBase", DEVICE_NS);
    if (!urlBase.empty())
    {
        base = CombineUrl(_descriptionUrl, urlBase);
        if (!IsGatewayUrl(base, _gateway))
        {
            _error = "URLBase が既定ゲートウェイ外です。";
            return false;
        }
    }
    // 検証済みの基準URLで制御サービスを集め、対応サービスがない記述は失敗にします。
    CollectServices(root.get(), base, _gateway, _services);
    if (_services.empty())
    {
        _error = "利用可能な WAN 接続サービスがありません。";
        return false;
    }
    _error.clear();
    return true;
}

/** @brief エスケープ済みの SOAP XML を生成します。 */
// SOAP Envelope と操作要素を作り、引数の値をXMLエスケープして追加します。
std::string UpnpProtocol::BuildRequest(std::string_view _action, std::string_view _serviceType, const std::vector<std::pair<std::string, std::string>>& _arguments)
{
    const std::string actionCopy(_action), typeCopy(_serviceType);
    std::string xml = "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" + actionCopy + " xmlns:u=\"" + typeCopy + "\">";
    for (const auto& [name, value] : _arguments)
    {
        xml += "<" + name + ">" + EscapeXml(value) + "</" + name + ">";
    }
    xml += "</u:" + actionCopy + "></s:Body></s:Envelope>";
    return xml;
}

/** @brief 空の RemoteHost と UDP を固定した照会引数を作ります。 */
// 照会対象ポートを文字列化し、RemoteHost は空、Protocol は UDP に設定します。
std::vector<std::pair<std::string, std::string>> UpnpProtocol::FindArguments(std::uint16_t _externalPort)
{
    return { {"NewRemoteHost", ""}, {"NewExternalPort", std::to_string(_externalPort)}, {"NewProtocol", "UDP"} };
}

/** @brief 無期限の UDP マッピング追加引数を作ります。 */
// 内外ポート・転送先・有効状態・説明文を並べ、リース時間を0に設定します。
std::vector<std::pair<std::string, std::string>> UpnpProtocol::AddArguments(const PortMappingEntry& _entry)
{
    const char* enabled = "0";
    if (_entry.m_isEnabled)
    {
        enabled = "1";
    }
    return { {"NewRemoteHost", ""}, {"NewExternalPort", std::to_string(_entry.m_externalPort)}, {"NewProtocol", "UDP"},
        {"NewInternalPort", std::to_string(_entry.m_internalPort)}, {"NewInternalClient", _entry.m_internalAddress}, {"NewEnabled", enabled},
        {"NewPortMappingDescription", _entry.m_description}, {"NewLeaseDuration", "0"} };
}

/** @brief 空の RemoteHost と UDP を固定した削除引数を作ります。 */
// FindArguments と同じポート・RemoteHost・UDP指定を削除要求にも使います。
std::vector<std::pair<std::string, std::string>> UpnpProtocol::DeleteArguments(std::uint16_t _externalPort)
{
    return FindArguments(_externalPort);
}

/** @brief SOAP の成功応答または正式な UPnP fault を解釈します。 */
// HTTP状態とSOAP構造を検証し、成功値を抽出します。既存照会の正式な714 faultだけを未登録として扱います。
UpnpProtocol::RESULT UpnpProtocol::ParseResponse(const HttpResponse& _response, std::string_view _action, std::string_view _serviceType, std::vector<std::pair<std::string, std::string>>& _values, std::string& _error)
{
    _values.clear();
    std::unique_ptr<XmlNode> root;
    const bool parsed = ParseXml(_response.m_body, root);
    if (!parsed || root->m_name != "Envelope" || root->m_ns != SOAP_NS)
    {
        _error = "SOAP XML が不正です (HTTP " + std::to_string(_response.m_status) + ")。";
        return RESULT::ERROR_VALUE;
    }
    const auto* body = Child(root.get(), "Body", SOAP_NS);
    if (!body)
    {
        _error = "SOAP Body がありません。";
        return RESULT::ERROR_VALUE;
    }
    // HTTP 500はSOAP Faultとして解析し、既存照会の正式な714応答だけを「未登録」にします。
    if (_response.m_status == 500)
    {
        const auto* fault = Child(body, "Fault", SOAP_NS);
        const auto* detail = Child(fault, "detail", "");
        const auto* upnp = Child(detail, "UPnPError", ERROR_NS);
        const auto faultCode = ChildText(fault, "faultcode", "");
        const auto faultString = ChildText(fault, "faultstring", "");
        const auto code = ChildText(upnp, "errorCode", ERROR_NS);
        const auto description = ChildText(upnp, "errorDescription", ERROR_NS);
        std::string descriptionSuffix;
        if (!description.empty())
        {
            descriptionSuffix = ": " + description;
        }
        _error = "SOAP " + std::string(_action) + " HTTP 500 fault " + code + descriptionSuffix;
        const auto separator = faultCode.rfind(':');
        bool clientFault = false;
        if (separator == faultCode.npos)
        {
            clientFault = faultCode == "Client";
        }
        else
        {
            clientFault = faultCode.substr(separator + 1) == "Client";
        }
        if (_action == "GetSpecificPortMappingEntry" && clientFault && faultString == "UPnPError" && code == "714")
        {
            return RESULT::NOT_FOUND;
        }
        return RESULT::ERROR_VALUE;
    }
    if (_response.m_status != 200)
    {
        _error = "SOAP " + std::string(_action) + " HTTP " + std::to_string(_response.m_status);
        return RESULT::ERROR_VALUE;
    }
    // 成功時も要求した操作と名前空間を照合し、葉要素の名前と値を取り出します。
    const auto* result = Child(body, std::string(_action) + "Response", _serviceType);
    if (!result)
    {
        _error = "SOAP " + std::string(_action) + " 応答がありません。";
        return RESULT::ERROR_VALUE;
    }
    for (const auto& child : result->m_children)
    {
        if (!child->m_children.empty() || (child->m_ns != _serviceType && !child->m_ns.empty()))
        {
            _error = "SOAP 応答の子要素が不正です。";
            return RESULT::ERROR_VALUE;
        }
        _values.emplace_back(child->m_name, Trim(child->m_text));
    }
    _error.clear();
    return RESULT::SUCCESS;
}

/** @brief 既存マッピングの必須値と型を確認します。 */
// 内部ポート・IPv4・有効フラグ・説明文を検証し、UDPの照会結果として entry に格納します。
bool UpnpProtocol::ParseMapping(const std::vector<std::pair<std::string, std::string>>& _values, std::uint16_t _externalPort, PortMappingEntry& _entry)
{
    const auto internalPort = Value(_values, "NewInternalPort");
    const auto address = Value(_values, "NewInternalClient");
    const auto enabled = Value(_values, "NewEnabled");
    const auto description = Value(_values, "NewPortMappingDescription");
    std::uint16_t parsedPort = 0;
    in_addr parsedAddress{};
    bool isEnabled = false;
    if (!internalPort)
    {
        return false;
    }
    if (!Port(*internalPort, parsedPort))
    {
        return false;
    }
    if (!address)
    {
        return false;
    }
    if (inet_pton(AF_INET, address->c_str(), &parsedAddress) != 1)
    {
        return false;
    }
    if (!enabled)
    {
        return false;
    }
    if (!Boolean(*enabled, isEnabled))
    {
        return false;
    }
    if (!description)
    {
        return false;
    }
    // 必須値の検証が全部通った後で、呼び出し側へ返す登録内容をまとめて更新します。
    _entry = { _externalPort, parsedPort, *address, "UDP", *description, isEnabled };
    return true;
}

/** @brief GetExternalIPAddress の数値 IPv4 を確認します。 */
// 重複しない NewExternalIPAddress を取り出し、数値IPv4として解析できる場合だけ返します。
std::optional<std::string> UpnpProtocol::ParseExternalAddress(const std::vector<std::pair<std::string, std::string>>& _values)
{
    const auto address = Value(_values, "NewExternalIPAddress");
    in_addr numeric{};
    if (!address)
    {
        return std::nullopt;
    }
    if (inet_pton(AF_INET, address->c_str(), &numeric) != 1)
    {
        return std::nullopt;
    }
    return address;
}

struct UpnpPortMapper::Impl
{
    bool m_winsockStarted = false;
    bool m_discoveryAttempted = false;
    bool m_unavailable = false;
    std::string m_localIPv4;
    std::string m_gateway;
    UpnpProtocol::Service m_selected;
    std::string m_error;

    /** @brief SSDP で候補を発見し Connected のサービスを選びます。 @return 利用可能なら true です。 */
    // 経路選択IPv4とゲートウェイからIGDを一度探索し、WAN接続状態と取得できたNAT状態を確認します。
    bool Ensure()
    {
        // 選択済みサービスを再利用し、探索に失敗したインスタンスでは探索を繰り返しません。
        if (!m_selected.m_type.empty())
        {
            return true;
        }
        if (m_discoveryAttempted)
        {
            return false;
        }
        m_discoveryAttempted = true;
        if (!m_winsockStarted)
        {
            m_unavailable = true;
            m_error = "Winsock を初期化できません。";
            return false;
        }
        const auto local = LocalAddressQuery::GetRouteSelectedIPv4();
        if (!local)
        {
            m_unavailable = true;
            m_error = "経路選択 IPv4 がありません。";
            return false;
        }
        m_localIPv4 = *local;
        const auto gateway = DefaultGateway(m_localIPv4);
        if (!gateway)
        {
            m_unavailable = true;
            m_error = "既定 IPv4 ゲートウェイがありません。";
            return false;
        }
        m_gateway = *gateway;
        // OSが選んだ経路のゲートウェイを探索し、取得した機器記述を候補ごとに確認します。
        const auto locations = Discover(m_localIPv4, m_gateway);
        if (locations.empty())
        {
            m_unavailable = true;
            m_error = "既定ゲートウェイから IGD の SSDP 応答がありません。";
            return false;
        }
        for (const auto& location : locations)
        {
            UpnpProtocol::HttpResponse description;
            std::string failure;
            const bool requested = Request(location, m_gateway, {}, {}, {}, description, failure);
            if (!requested || description.m_status != 200)
            {
                if (failure.empty())
                {
                    m_error = "機器記述 HTTP 応答が不正です。";
                }
                else
                {
                    m_error = failure;
                }
                continue;
            }
            std::vector<UpnpProtocol::Service> services;
            if (!UpnpProtocol::ParseDescription(description.m_body, location, m_gateway, services, failure))
            {
                m_error = failure;
                continue;
            }
            for (const auto& service : services)
            {
                // WAN接続がConnectedのサービスだけを採用候補に残します。
                UpnpProtocol::HttpResponse status;
                const auto body = UpnpProtocol::BuildRequest("GetStatusInfo", service.m_type, {});
                if (!Request(service.m_controlUrl, m_gateway, "GetStatusInfo", service.m_type, body, status, failure))
                {
                    m_error = failure;
                    continue;
                }
                std::vector<std::pair<std::string, std::string>> values;
                if (UpnpProtocol::ParseResponse(status, "GetStatusInfo", service.m_type, values, failure) != UpnpProtocol::RESULT::SUCCESS)
                {
                    m_error = failure;
                    continue;
                }
                if (Value(values, "NewConnectionStatus") != "Connected")
                {
                    m_error = "WAN 接続サービスが Connected ではありません。";
                    continue;
                }
                // NAT状態が取得できた場合は有効か確認し、無効・不正な値なら次のサービスを試します。
                UpnpProtocol::HttpResponse natStatus;
                const auto natRequest = UpnpProtocol::BuildRequest("GetNATRSIPStatus", service.m_type, {});
                if (Request(service.m_controlUrl, m_gateway, "GetNATRSIPStatus", service.m_type, natRequest, natStatus, failure))
                {
                    std::vector<std::pair<std::string, std::string>> natValues;
                    if (UpnpProtocol::ParseResponse(natStatus, "GetNATRSIPStatus", service.m_type, natValues, failure) == UpnpProtocol::RESULT::SUCCESS)
                    {
                        bool isEnabled = false;
                        const auto value = Value(natValues, "NewNATEnabled");
                        bool validEnabled = false;
                        if (value)
                        {
                            validEnabled = Boolean(*value, isEnabled);
                        }
                        if (!validEnabled || !isEnabled)
                        {
                            m_error = "WAN 接続サービスの NAT が無効または不正です。";
                            continue;
                        }
                    }
                }
                m_selected = service;
                m_error.clear();
                return true;
            }
        }
        return false;
    }

    /** @brief 選択サービスへ SOAP を一回だけ送ります。 @param[in] _action 操作名です。 @param[in] _arguments 入力です。 @param[out] _values 出力です。 @return SOAP 結果です。 */
    // 利用サービスを確保して要求XMLを送信し、HTTP応答をSOAP結果へ変換します。
    UpnpProtocol::RESULT Call(std::string_view _action, const std::vector<std::pair<std::string, std::string>>& _arguments, std::vector<std::pair<std::string, std::string>>& _values)
    {
        if (!Ensure())
        {
            return UpnpProtocol::RESULT::ERROR_VALUE;
        }
        UpnpProtocol::HttpResponse response;
        const auto request = UpnpProtocol::BuildRequest(_action, m_selected.m_type, _arguments);
        if (!Request(m_selected.m_controlUrl, m_gateway, _action, m_selected.m_type, request, response, m_error))
        {
            return UpnpProtocol::RESULT::ERROR_VALUE;
        }
        return UpnpProtocol::ParseResponse(response, _action, m_selected.m_type, _values, m_error);
    }
};

/** @brief Winsock の利用を開始します。 */
// 内部状態を作り、WSAStartup の成功を記録します。
UpnpPortMapper::UpnpPortMapper() : m_impl(std::make_unique<Impl>())
{
    WSADATA data{};
    m_impl->m_winsockStarted = WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

/** @brief Winsock の利用を終了します。 */
// このインスタンスで Winsock を初期化できた場合だけ WSACleanup を呼びます。
UpnpPortMapper::~UpnpPortMapper()
{
    if (m_impl->m_winsockStarted)
    {
        WSACleanup();
    }
}

/** @brief GetSpecificPortMappingEntry を使って既存 UDP マッピングを照会します。 */
// SOAP結果を未登録・利用不可・失敗に振り分け、成功時は項目を検証して entry に格納します。
PORT_MAPPING_LOOKUP_RESULT UpnpPortMapper::FindExisting(std::uint16_t _externalPort, PortMappingEntry& _entry)
{
    std::vector<std::pair<std::string, std::string>> values;
    const auto result = m_impl->Call("GetSpecificPortMappingEntry", UpnpProtocol::FindArguments(_externalPort), values);
    if (result == UpnpProtocol::RESULT::NOT_FOUND)
    {
        m_impl->m_error.clear();
        return PORT_MAPPING_LOOKUP_RESULT::NOT_FOUND;
    }
    if (result != UpnpProtocol::RESULT::SUCCESS)
    {
        if (m_impl->m_unavailable)
        {
            return PORT_MAPPING_LOOKUP_RESULT::UNAVAILABLE;
        }
        return PORT_MAPPING_LOOKUP_RESULT::ERROR_VALUE;
    }
    if (!UpnpProtocol::ParseMapping(values, _externalPort, _entry))
    {
        m_impl->m_error = "既存 UDP マッピングの値が不正です。";
        return PORT_MAPPING_LOOKUP_RESULT::ERROR_VALUE;
    }
    return PORT_MAPPING_LOOKUP_RESULT::FOUND;
}

/** @brief NewLeaseDuration=0 の UDP マッピングを一回だけ追加します。 */
// UDP設定と経路選択IPv4への一致を確認し、AddPortMapping の成功を返します。
bool UpnpPortMapper::Add(const PortMappingEntry& _entry)
{
    in_addr address{};
    bool validEntry = _entry.m_externalPort != 0 && _entry.m_internalPort != 0 && _entry.m_protocol == "UDP";
    if (validEntry)
    {
        validEntry = inet_pton(AF_INET, _entry.m_internalAddress.c_str(), &address) == 1;
    }
    if (!validEntry)
    {
        m_impl->m_error = "追加する UDP マッピングが不正です。";
        return false;
    }
    // 使用する経路を確定させ、転送先がこのPCの経路選択IPv4と一致することを確認します。
    if (!m_impl->Ensure())
    {
        return false;
    }
    if (_entry.m_internalAddress != m_impl->m_localIPv4)
    {
        m_impl->m_error = "追加先 IPv4 が経路選択 IPv4 と一致しません。";
        return false;
    }
    std::vector<std::pair<std::string, std::string>> values;
    return m_impl->Call("AddPortMapping", UpnpProtocol::AddArguments(_entry), values) == UpnpProtocol::RESULT::SUCCESS;
}

/** @brief DeletePortMapping を一回だけ送ります。 */
// 対象の外側UDPポートで削除要求を作り、SOAP操作の成功を返します。
bool UpnpPortMapper::Remove(std::uint16_t _externalPort)
{
    std::vector<std::pair<std::string, std::string>> values;
    return m_impl->Call("DeletePortMapping", UpnpProtocol::DeleteArguments(_externalPort), values) == UpnpProtocol::RESULT::SUCCESS;
}

/** @brief GetExternalIPAddress の有効な IPv4 を返します。 */
// 外側アドレスを照会して数値IPv4を検証し、不正な応答はエラーを記録して nullopt にします。
std::optional<std::string> UpnpPortMapper::GetExternalIPv4()
{
    std::vector<std::pair<std::string, std::string>> values;
    if (m_impl->Call("GetExternalIPAddress", {}, values) != UpnpProtocol::RESULT::SUCCESS)
    {
        return std::nullopt;
    }
    auto address = UpnpProtocol::ParseExternalAddress(values);
    if (!address)
    {
        m_impl->m_error = "外側 IPv4 の値が不正です。";
    }
    return address;
}

/** @brief 直近の SSDP/HTTP/SOAP エラーを返します。 */
// 内部状態に保存した直近のエラー文字列をコピーして返します。
std::string UpnpPortMapper::GetLastError() const { return m_impl->m_error; }
