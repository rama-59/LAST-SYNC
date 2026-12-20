#include "UpnpIPv6PinholeMapper.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <oleauto.h>
#include <upnp.h>
#include <wrl/client.h>

#include <array>
#include <charconv>
#include <functional>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "ws2_32.lib")

namespace
{
    using Microsoft::WRL::ComPtr;
    constexpr std::wstring_view FIREWALL_SERVICE = L"urn:schemas-upnp-org:service:WANIPv6FirewallControl:1";
    constexpr std::array<const wchar_t*, 2> IGD_TYPES = {
        L"urn:schemas-upnp-org:device:InternetGatewayDevice:2",
        L"urn:schemas-upnp-org:device:InternetGatewayDevice:1"
    };

    /** @brief BSTR を確実に解放する小さな所有型です。 */
    struct BString
    {
        BSTR m_value = nullptr;
        /** @brief ワイド文字列を割り当てます。 @param[in] _value 元文字列です。 */
        // SysAllocString で所有する BSTR を確保します。
        explicit BString(const wchar_t* _value) : m_value(SysAllocString(_value)) {}
        /** @brief BSTR を解放します。 */
        // 所有している文字列を SysFreeString に渡します。
        ~BString() { SysFreeString(m_value); }
        // コピー構築を禁止し、同じ BSTR の二重解放を防ぎます。
        BString(const BString&) = delete;
        // コピー代入を禁止し、所有文字列の共有や解放漏れを防ぎます。
        BString& operator=(const BString&) = delete;
    };

    /** @brief VARIANT と所有する SAFEARRAY を確実に解放します。 */
    struct VariantValue
    {
        VARIANT m_value;
        /** @brief 空の VARIANT を作ります。 */
        // VariantInit で型と値を初期状態にします。
        VariantValue() { VariantInit(&m_value); }
        /** @brief VARIANT を解放します。 */
        // VariantClear で保持する文字列や配列も解放します。
        ~VariantValue() { VariantClear(&m_value); }
        // コピー構築を禁止し、同じ VARIANT リソースの二重解放を防ぎます。
        VariantValue(const VariantValue&) = delete;
        // コピー代入を禁止し、所有リソースの共有や解放漏れを防ぎます。
        VariantValue& operator=(const VariantValue&) = delete;
    };

    /** @brief COM のワイド文字列を UTF-8 に変換します。 @param[in] _value 元文字列です。 @return UTF-8 文字列です。 */
    // BSTR の長さから変換先を確保し、WideCharToMultiByte でUTF-8へ変換します。
    std::string ToUtf8(BSTR _value)
    {
        if (!_value)
        {
            return {};
        }
        const int length = WideCharToMultiByte(CP_UTF8, 0, _value, SysStringLen(_value), nullptr, 0, nullptr, nullptr);
        if (length <= 0)
        {
            return {};
        }
        std::string result(length, '\0');
        WideCharToMultiByte(CP_UTF8, 0, _value, SysStringLen(_value), result.data(), length, nullptr, nullptr);
        return result;
    }

    /** @brief UTF-8 文字列をワイド文字列に変換します。 @param[in] _value 元文字列です。 @return 不正な文字列なら空値です。 */
    // 必要長を求めてUTF-16へ変換し、不正なUTF-8や変換失敗は nullopt にします。
    std::optional<std::wstring> ToWide(const std::string& _value)
    {
        const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, _value.data(), static_cast<int>(_value.size()), nullptr, 0);
        if (length <= 0)
        {
            return std::nullopt;
        }
        std::wstring result(length, L'\0');
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, _value.data(), static_cast<int>(_value.size()), result.data(), length))
        {
            return std::nullopt;
        }
        return result;
    }

    /** @brief HRESULT と機器の説明をエラー表示へ変換します。 @param[in] _action 操作名です。 @param[in] _result COM 結果です。 @param[in] _detail 機器の説明です。 @return エラー文です。 */
    // HRESULT を16進表示し、対応する UPnP コード・補足説明・機器の文字列を連結します。
    std::string ActionError(const char* _action, HRESULT _result, const VARIANT& _detail)
    {
        std::ostringstream message;
        message << _action << " に失敗しました (HRESULT 0x" << std::hex << std::uppercase << static_cast<std::uint32_t>(_result);
        // UPnP用のHRESULT範囲なら機器のエラー番号へ戻し、代表的な失敗理由を付けます。
        const auto code = static_cast<std::uint32_t>(_result);
        if (code >= 0x80040300 && code <= 0x8004042B)
        {
            const auto upnpCode = 600 + code - 0x80040300;
            message << ", UPnP " << std::dec << upnpCode;
            if (upnpCode == 606)
            {
                message << ": ルーターが操作を許可しません。指定した内部 IPv6 が操作元のアドレスと異なる場合もあります";
            }
            if (upnpCode == 701)
            {
                message << ": ルーターのピンホール容量が不足しています";
            }
            if (upnpCode == 702)
            {
                message << ": ルーターの IPv6 ファイアウォールが無効です";
            }
            if (upnpCode == 703)
            {
                message << ": ルーターはピンホールの作成を許可していません";
            }
            if (upnpCode == 704)
            {
                message << ": 指定されたピンホール ID が存在しません";
            }
            if (upnpCode == 705)
            {
                message << ": 指定されたプロトコルは使用できません";
            }
            if (upnpCode == 708)
            {
                message << ": 内部 IPv6 アドレスのワイルドカードは許可されません";
            }
        }
        message << ')';
        if (_detail.vt == VT_BSTR && _detail.bstrVal)
        {
            message << ": " << ToUtf8(_detail.bstrVal);
        }
        return message.str();
    }

    /** @brief SAFEARRAY に入れる VARIANT を生成します。 @param[in] _value BSTR の内容です。 @return 生成結果です。 */
    // VARIANT を初期化して型を VT_BSTR にし、入力文字列を複製します。
    VARIANT StringArg(const wchar_t* _value)
    {
        VARIANT result;
        VariantInit(&result);
        result.vt = VT_BSTR;
        result.bstrVal = SysAllocString(_value);
        return result;
    }

    /** @brief SAFEARRAY に入れる ui2 値を生成します。 @param[in] _value 数値です。 @return 生成結果です。 */
    // VARIANT を初期化して型を VT_UI2 にし、16ビット値を格納します。
    VARIANT Ui2Arg(std::uint16_t _value)
    {
        VARIANT result;
        VariantInit(&result);
        result.vt = VT_UI2;
        result.uiVal = _value;
        return result;
    }

    /** @brief SAFEARRAY に入れる ui4 値を生成します。 @param[in] _value 数値です。 @return 生成結果です。 */
    // VARIANT を初期化して型を VT_UI4 にし、32ビット値を格納します。
    VARIANT Ui4Arg(std::uint32_t _value)
    {
        VARIANT result;
        VariantInit(&result);
        result.vt = VT_UI4;
        result.ulVal = _value;
        return result;
    }

    /** @brief UPnP の数値出力を符号なし 32 bit 値として読み取ります。 @param[in] _value 出力値です。 @return 有効な数値です。 */
    // 整数型または数値文字列を読み、負数・範囲外・不正な型は nullopt にします。
    std::optional<std::uint32_t> ReadUnsigned(const VARIANT& _value)
    {
        switch (_value.vt)
        {
        case VT_UI1: return _value.bVal;
        case VT_UI2: return _value.uiVal;
        case VT_UI4: return _value.ulVal;
        case VT_I1:
            if (_value.cVal < 0)
            {
                return std::nullopt;
            }
            return std::optional<std::uint32_t>(_value.cVal);
        case VT_I2:
            if (_value.iVal < 0)
            {
                return std::nullopt;
            }
            return std::optional<std::uint32_t>(_value.iVal);
        case VT_I4:
            if (_value.lVal < 0)
            {
                return std::nullopt;
            }
            return std::optional<std::uint32_t>(_value.lVal);
        // 数値が文字列で返る機器にも対応し、途中までしか読めない値は拒否します。
        case VT_BSTR:
        {
            if (!_value.bstrVal)
            {
                return std::nullopt;
            }
            const auto text = ToUtf8(_value.bstrVal);
            std::uint32_t result = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
            if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size())
            {
                return std::optional<std::uint32_t>(result);
            }
            return std::nullopt;
        }
        default: return std::nullopt;
        }
    }

    /** @brief UPnP の boolean 出力を読み取ります。 @param[in] _value 出力値です。 @return 有効な真偽値です。 */
    // COM真偽値、対応する文字列表現、数値0/1を受け付け、それ以外は nullopt にします。
    std::optional<bool> ReadBoolean(const VARIANT& _value)
    {
        if (_value.vt == VT_BOOL)
        {
            return _value.boolVal != VARIANT_FALSE;
        }
        if (_value.vt == VT_BSTR && _value.bstrVal)
        {
            const std::wstring text(_value.bstrVal, SysStringLen(_value.bstrVal));
            if (text == L"1" || text == L"true" || text == L"TRUE")
            {
                return true;
            }
            if (text == L"0" || text == L"false" || text == L"FALSE")
            {
                return false;
            }
        }
        const auto numeric = ReadUnsigned(_value);
        if (numeric && *numeric <= 1)
        {
            return *numeric == 1;
        }
        return std::nullopt;
    }

    /** @brief VARIANT 配列から指定位置を読み取ります。 @param[in] _array 配列です。 @param[in] _index 添字です。 @param[out] _value 読み取り先です。 @return 成功した場合は true です。 */
    // VARIANT 配列の型と添字範囲を確認してから SafeArrayGetElement で要素を取得します。
    bool GetArrayElement(const VARIANT& _array, LONG _index, VARIANT& _value)
    {
        if (_array.vt != (VT_ARRAY | VT_VARIANT) || !_array.parray)
        {
            return false;
        }
        LONG lower = 0;
        LONG upper = -1;
        if (FAILED(SafeArrayGetLBound(_array.parray, 1, &lower)))
        {
            return false;
        }
        if (FAILED(SafeArrayGetUBound(_array.parray, 1, &upper)))
        {
            return false;
        }
        if (!(_index >= lower))
        {
            return false;
        }
        if (!(_index <= upper))
        {
            return false;
        }
        return SUCCEEDED(SafeArrayGetElement(_array.parray, &_index, &_value));
    }

    /** @brief UPnP アクションを呼び出し、入出力を安全に解放します。 @param[in] _service サービスです。 @param[in] _name 操作名です。 @param[in] _args 入力引数です。 @param[out] _output 出力引数です。 @param[out] _error エラーです。 @return 成功した場合は true です。 */
    // 入力を SAFEARRAY に詰めて InvokeAction を実行し、失敗時はCOM結果からエラー文を作ります。
    bool Invoke(IUPnPService* _service, const wchar_t* _name, std::vector<VARIANT>& _args, VARIANT& _output, std::string& _error)
    {
        // COM呼び出しが要求するVARIANT配列を作り、指定順で入力引数を複製します。
        VariantValue input, returned;
        input.m_value.vt = VT_ARRAY | VT_VARIANT;
        input.m_value.parray = SafeArrayCreateVector(VT_VARIANT, 0, static_cast<ULONG>(_args.size()));
        if (!input.m_value.parray)
        {
            _error = "UPnP 引数配列を確保できません。";
            return false;
        }
        for (LONG i = 0; i < static_cast<LONG>(_args.size()); ++i)
        {
            if (FAILED(SafeArrayPutElement(input.m_value.parray, &i, &_args[i])))
            {
                _error = "UPnP 引数を設定できません。";
                return false;
            }
        }
        // 操作名をBSTRへ変換して実行し、失敗時は機器から返った説明もエラー文に含めます。
        BString action(_name);
        if (!action.m_value)
        {
            _error = "UPnP 操作名を確保できません。";
            return false;
        }
        const HRESULT result = _service->InvokeAction(action.m_value, input.m_value, &_output, &returned.m_value);
        if (FAILED(result))
        {
            const auto label = ToUtf8(action.m_value);
            _error = ActionError(label.c_str(), result, returned.m_value);
            return false;
        }
        return true;
    }

    /** @brief COM コレクションのデバイスを順に処理します。 @param[in] _devices コレクションです。 @param[in] _callback デバイス処理です。 @return 列挙が成功した場合は true です。 */
    // 列挙子から IUPnPDevice を取り出してコールバックへ渡し、不正要素や列挙失敗を報告します。
    bool ForEachDevice(IUPnPDevices* _devices, const std::function<void(IUPnPDevice*)>& _callback)
    {
        ComPtr<IUnknown> unknown;
        if (FAILED(_devices->get__NewEnum(unknown.GetAddressOf())))
        {
            return false;
        }
        if (!unknown)
        {
            return false;
        }
        ComPtr<IEnumVARIANT> iterator;
        if (FAILED(unknown.As(&iterator)))
        {
            return false;
        }
        VariantValue item;
        ULONG fetched = 0;
        HRESULT result = S_OK;
        bool invalidItem = false;
        // 列挙した各要素を目的のCOM型へ変換します。不正要素は記録し、取得済みの値を毎回解放します。
        while (true)
        {
            result = iterator->Next(1, &item.m_value, &fetched);
            if (result != S_OK || fetched != 1)
            {
                break;
            }
            ComPtr<IUPnPDevice> device;
            if (item.m_value.vt == VT_DISPATCH && item.m_value.pdispVal)
            {
                item.m_value.pdispVal->QueryInterface(IID_PPV_ARGS(device.GetAddressOf()));
            }
            if (device)
            {
                _callback(device.Get());
            }
            else
            {
                invalidItem = true;
            }
            VariantClear(&item.m_value);
        }
        return result == S_FALSE && !invalidItem;
    }

    /** @brief COM コレクションのサービスを順に処理します。 @param[in] _services コレクションです。 @param[in] _callback サービス処理です。 @return 列挙が成功した場合は true です。 */
    // 列挙子から IUPnPService を取り出してコールバックへ渡し、不正要素や列挙失敗を報告します。
    bool ForEachService(IUPnPServices* _services, const std::function<void(IUPnPService*)>& _callback)
    {
        ComPtr<IUnknown> unknown;
        if (FAILED(_services->get__NewEnum(unknown.GetAddressOf())))
        {
            return false;
        }
        if (!unknown)
        {
            return false;
        }
        ComPtr<IEnumVARIANT> iterator;
        if (FAILED(unknown.As(&iterator)))
        {
            return false;
        }
        VariantValue item;
        ULONG fetched = 0;
        HRESULT result = S_OK;
        bool invalidItem = false;
        // 列挙した各要素を目的のCOM型へ変換します。不正要素は記録し、取得済みの値を毎回解放します。
        while (true)
        {
            result = iterator->Next(1, &item.m_value, &fetched);
            if (result != S_OK || fetched != 1)
            {
                break;
            }
            ComPtr<IUPnPService> service;
            if (item.m_value.vt == VT_DISPATCH && item.m_value.pdispVal)
            {
                item.m_value.pdispVal->QueryInterface(IID_PPV_ARGS(service.GetAddressOf()));
            }
            if (service)
            {
                _callback(service.Get());
            }
            else
            {
                invalidItem = true;
            }
            VariantClear(&item.m_value);
        }
        return result == S_FALSE && !invalidItem;
    }

    /** @brief IGD 内の子デバイスとサービスを再帰的に調べます。 @param[in] _device 調査するデバイスです。 @param[out] _service 発見したサービスです。 @param[out] _name ルーター名です。 @param[out] _inspectionFailed 読み取り失敗です。 */
    // 表示名とサービス種別を読み、未発見なら子デバイスを探索します。読み取り失敗はフラグに残します。
    void FindFirewallService(IUPnPDevice* _device, ComPtr<IUPnPService>& _service, std::string& _name, bool& _inspectionFailed)
    {
        if (_service)
        {
            return;
        }
        if (_name.empty())
        {
            BSTR friendly = nullptr;
            if (SUCCEEDED(_device->get_FriendlyName(&friendly)))
            {
                _name = ToUtf8(friendly);
            }
            SysFreeString(friendly);
        }
        // 現在のデバイスが公開するサービスを調べ、IPv6ファイアウォール制御の型と照合します。
        ComPtr<IUPnPServices> services;
        const HRESULT servicesResult = _device->get_Services(services.GetAddressOf());
        if (FAILED(servicesResult))
        {
            _inspectionFailed = true;
        }
        if (SUCCEEDED(servicesResult) && services)
        {
            if (!ForEachService(services.Get(), [&](IUPnPService* _candidate)
            {
                BSTR type = nullptr;
                const HRESULT typeResult = _candidate->get_ServiceTypeIdentifier(&type);
                if (FAILED(typeResult))
                {
                    _inspectionFailed = true;
                }
                if (SUCCEEDED(typeResult) && type &&
                    std::wstring_view(type, SysStringLen(type)) == FIREWALL_SERVICE)
                {
                    _service = _candidate;
                }
                SysFreeString(type);
            }))
            {
                _inspectionFailed = true;
            }
        }
        if (_service)
        {
            return;
        }
        // 現在のデバイスで見つからなければ、内蔵された子デバイスにも探索を進めます。
        VARIANT_BOOL hasChildren = VARIANT_FALSE;
        if (FAILED(_device->get_HasChildren(&hasChildren)))
        {
            _inspectionFailed = true;
            return;
        }
        if (hasChildren == VARIANT_FALSE)
        {
            return;
        }
        ComPtr<IUPnPDevices> children;
        const HRESULT childrenResult = _device->get_Children(children.GetAddressOf());
        if (FAILED(childrenResult))
        {
            _inspectionFailed = true;
        }
        if (SUCCEEDED(childrenResult) && children)
        {
            if (!ForEachDevice(children.Get(), [&](IUPnPDevice* _child) { FindFirewallService(_child, _service, _name, _inspectionFailed); }))
            {
                _inspectionFailed = true;
            }
        }
    }

    /** @brief UDP 宛先として使える IPv6 リテラルを検証します。 @param[in] _address 検証対象です。 @return 有効なら true です。 */
    // 数値IPv6に解析し、未指定・マルチキャスト・リンクローカルなどの除外条件を確認します。
    bool IsUsableIPv6(const std::string& _address)
    {
        IN6_ADDR parsed{};
        if (InetPtonA(AF_INET6, _address.c_str(), &parsed) != 1)
        {
            return false;
        }
        const auto* bytes = parsed.u.Byte;
        bool allZero = true;
        for (const auto byte : parsed.u.Byte)
        {
            allZero &= byte == 0;
        }
        return !allZero && bytes[0] != 0xFF && !(bytes[0] == 0xFE && (bytes[1] & 0xC0) == 0x80) &&
            !(bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0 && bytes[4] == 0 && bytes[5] == 0 &&
              bytes[6] == 0 && bytes[7] == 0 && bytes[8] == 0 && bytes[9] == 0 && bytes[10] == 0 && bytes[11] == 1) &&
            !(bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0 && bytes[4] == 0 && bytes[5] == 0 &&
              bytes[6] == 0 && bytes[7] == 0 && bytes[8] == 0 && bytes[9] == 0 && bytes[10] == 0xFF && bytes[11] == 0xFF);
    }
}

struct UpnpIPv6PinholeMapper::Impl
{
    ComPtr<IUPnPService> m_service;
    bool m_comInitialized = false;
    bool m_ready = false;
    std::string m_error;
    std::string m_routerName;
};

/** @brief 現在のワーカースレッドで COM を初期化します。 */
// COM をマルチスレッド方式で初期化し、成功フラグまたはエラーを保持します。
UpnpIPv6PinholeMapper::UpnpIPv6PinholeMapper() : m_impl(std::make_unique<Impl>())
{
    const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(result))
    {
        m_impl->m_comInitialized = true;
    }
    else
    {
        m_impl->m_error = ActionError("COM 初期化", result, VariantValue{}.m_value);
    }
}

/** @brief 同じワーカースレッドで COM 参照を解放します。 */
// サービス参照を解放し、このインスタンスで初期化できたCOMを終了します。
UpnpIPv6PinholeMapper::~UpnpIPv6PinholeMapper()
{
    m_impl->m_service.Reset();
    if (m_impl->m_comInitialized)
    {
        CoUninitialize();
    }
}

/** @brief IGD と WANIPv6FirewallControl サービスを探索します。 @return 利用可能状態です。 */
// IGDのサービスを探索し、GetFirewallStatus でファイアウォール有効状態と追加許可を確認します。
IPV6_PINHOLE_AVAILABILITY UpnpIPv6PinholeMapper::Discover()
{
    m_impl->m_service.Reset();
    m_impl->m_ready = false;
    m_impl->m_routerName.clear();
    if (!m_impl->m_comInitialized)
    {
        return IPV6_PINHOLE_AVAILABILITY::FAILED;
    }
    m_impl->m_error.clear();
    ComPtr<IUPnPDeviceFinder> finder;
    const HRESULT created = CoCreateInstance(CLSID_UPnPDeviceFinder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(finder.GetAddressOf()));
    if (FAILED(created))
    {
        m_impl->m_error = ActionError("UPnP 探索開始", created, VariantValue{}.m_value);
        return IPV6_PINHOLE_AVAILABILITY::FAILED;
    }
    // 探索APIが対応していればIPv4とIPv6の両方からルーターを探します。
    ComPtr<IUPnPAddressFamilyControl> family;
    if (SUCCEEDED(finder.As(&family)))
    {
        const HRESULT familyResult = family->SetAddressFamily(UPNP_ADDRESSFAMILY_BOTH);
        if (FAILED(familyResult))
        {
            m_impl->m_error = ActionError("UPnP IPv6 探索設定", familyResult, VariantValue{}.m_value);
            return IPV6_PINHOLE_AVAILABILITY::FAILED;
        }
    }

    // IGDの新旧バージョンを順に調べ、機器未検出・非対応・照会失敗を区別して記録します。
    bool foundGateway = false;
    bool searchSucceeded = false;
    bool inspectionFailed = false;
    HRESULT searchError = S_OK;
    for (const wchar_t* type : IGD_TYPES)
    {
        BString typeName(type);
        if (!typeName.m_value)
        {
            m_impl->m_error = "UPnP デバイス型を確保できません。";
            return IPV6_PINHOLE_AVAILABILITY::FAILED;
        }
        ComPtr<IUPnPDevices> devices;
        const HRESULT result = finder->FindByType(typeName.m_value, 0, devices.GetAddressOf());
        if (FAILED(result))
        {
            searchError = result;
            continue;
        }
        searchSucceeded = true;
        if (devices)
        {
            if (!ForEachDevice(devices.Get(), [&](IUPnPDevice* _device)
            {
                foundGateway = true;
                std::string candidateName;
                FindFirewallService(_device, m_impl->m_service, candidateName, inspectionFailed);
                if (m_impl->m_service || m_impl->m_routerName.empty())
                {
                    m_impl->m_routerName = std::move(candidateName);
                }
            }))
            {
                inspectionFailed = true;
            }
        }
        if (m_impl->m_service)
        {
            break;
        }
    }
    // サービスが見つからなかった理由を探索結果から確定し、利用不可の状態として返します。
    if (!m_impl->m_service)
    {
        if (!searchSucceeded)
        {
            m_impl->m_error = ActionError("IGD 探索", searchError, VariantValue{}.m_value);
            return IPV6_PINHOLE_AVAILABILITY::FAILED;
        }
        if (inspectionFailed)
        {
            m_impl->m_error = "IGD のデバイスまたはサービス一覧を読み取れません。";
            return IPV6_PINHOLE_AVAILABILITY::FAILED;
        }
        if (foundGateway)
        {
            m_impl->m_error = "IGD は見つかりましたが WANIPv6FirewallControl:1 サービスを公開していません。";
            return IPV6_PINHOLE_AVAILABILITY::UNSUPPORTED;
        }
        m_impl->m_error = "UPnP IGD ゲートウェイが見つかりません。";
        return IPV6_PINHOLE_AVAILABILITY::NOT_FOUND;
    }

    // サービスの存在だけでは利用可能とせず、ファイアウォールの有効状態と追加許可を照会します。
    std::vector<VARIANT> arguments;
    VariantValue output;
    if (!Invoke(m_impl->m_service.Get(), L"GetFirewallStatus", arguments, output.m_value, m_impl->m_error))
    {
        return IPV6_PINHOLE_AVAILABILITY::FAILED;
    }
    VariantValue enabled, allowed;
    bool validOutput = GetArrayElement(output.m_value, 0, enabled.m_value);
    if (validOutput)
    {
        validOutput = GetArrayElement(output.m_value, 1, allowed.m_value);
    }
    if (!validOutput)
    {
        m_impl->m_error = "GetFirewallStatus の応答形式が不正です。";
        return IPV6_PINHOLE_AVAILABILITY::FAILED;
    }
    // 応答の真偽値を検証し、無効と操作禁止を別の結果として通知します。
    const auto isEnabled = ReadBoolean(enabled.m_value);
    const auto isAllowed = ReadBoolean(allowed.m_value);
    if (!isEnabled || !isAllowed)
    {
        m_impl->m_error = "GetFirewallStatus の真偽値を読み取れません。";
        return IPV6_PINHOLE_AVAILABILITY::FAILED;
    }
    if (!*isEnabled)
    {
        m_impl->m_error = "ルーターの IPv6 ファイアウォールが無効です。";
        return IPV6_PINHOLE_AVAILABILITY::FIREWALL_DISABLED;
    }
    if (!*isAllowed)
    {
        m_impl->m_error = "ルーターは IPv6 ピンホールの追加を許可していません。";
        return IPV6_PINHOLE_AVAILABILITY::NOT_ALLOWED;
    }
    m_impl->m_ready = true;
    return IPV6_PINHOLE_AVAILABILITY::READY;
}

/** @brief UDP ピンホールを追加します。 @param[in] _request 宛先 IPv6、ポート、期限です。 @return 成功時の識別子です。 */
// IPv6・ポート・期限を検証して AddPinhole を呼び、応答のIDが16ビット範囲内か確認します。
std::optional<std::uint16_t> UpnpIPv6PinholeMapper::Add(const IPv6PinholeRequest& _request)
{
    m_impl->m_error.clear();
    if (!m_impl->m_ready)
    {
        m_impl->m_error = "IPv6 ファイアウォール制御サービスは利用可能状態ではありません。";
        return std::nullopt;
    }
    if (!IsUsableIPv6(_request.m_internalAddress) || _request.m_internalPort == 0 || _request.m_leaseSeconds == 0 || _request.m_leaseSeconds > 86400)
    {
        m_impl->m_error = "内部 IPv6、ポート、または期限 (1～86400 秒) が不正です。";
        return std::nullopt;
    }
    const auto wideAddress = ToWide(_request.m_internalAddress);
    if (!wideAddress)
    {
        m_impl->m_error = "内部 IPv6 の文字コードが不正です。";
        return std::nullopt;
    }
    // 相手側のIP・ポートは限定せず、このPCのIPv6・UDP(17)・期限を追加要求に設定します。
    std::vector<VARIANT> args = { StringArg(L""), Ui2Arg(0), StringArg(wideAddress->c_str()), Ui2Arg(_request.m_internalPort), Ui2Arg(17), Ui4Arg(_request.m_leaseSeconds) };
    VariantValue output;
    const bool success = Invoke(m_impl->m_service.Get(), L"AddPinhole", args, output.m_value, m_impl->m_error);
    // 引数が所有する文字列を解放し、成功応答から更新・削除に使うピンホールIDを取得します。
    for (auto& arg : args)
    {
        VariantClear(&arg);
    }
    if (!success)
    {
        return std::nullopt;
    }
    VariantValue id;
    if (!GetArrayElement(output.m_value, 0, id.m_value))
    {
        m_impl->m_error = "AddPinhole の識別子がありません。";
        return std::nullopt;
    }
    const auto number = ReadUnsigned(id.m_value);
    if (!number || *number > UINT16_MAX)
    {
        m_impl->m_error = "AddPinhole の識別子が範囲外です。";
        return std::nullopt;
    }
    return static_cast<std::uint16_t>(*number);
}

/** @brief ピンホールの期限を延長します。 @param[in] _id 識別子です。 @param[in] _leaseSeconds 新しい期限です。 @return 成功した場合は true です。 */
// サービスの準備状態と期限範囲を確認し、IDと新期限を UpdatePinhole へ渡します。
bool UpnpIPv6PinholeMapper::Update(std::uint16_t _id, std::uint32_t _leaseSeconds)
{
    m_impl->m_error.clear();
    if (!m_impl->m_ready)
    {
        m_impl->m_error = "IPv6 ファイアウォール制御サービスは利用可能状態ではありません。";
        return false;
    }
    if (_leaseSeconds == 0 || _leaseSeconds > 86400)
    {
        m_impl->m_error = "期限は 1～86400 秒で指定してください。";
        return false;
    }
    std::vector<VARIANT> args = { Ui2Arg(_id), Ui4Arg(_leaseSeconds) };
    VariantValue output;
    return Invoke(m_impl->m_service.Get(), L"UpdatePinhole", args, output.m_value, m_impl->m_error);
}

/** @brief ピンホールを削除します。 @param[in] _id 識別子です。 @return 成功した場合は true です。 */
// サービスの準備状態を確認し、指定IDを DeletePinhole へ渡します。
bool UpnpIPv6PinholeMapper::Remove(std::uint16_t _id)
{
    m_impl->m_error.clear();
    if (!m_impl->m_ready)
    {
        m_impl->m_error = "IPv6 ファイアウォール制御サービスは利用可能状態ではありません。";
        return false;
    }
    std::vector<VARIANT> args = { Ui2Arg(_id) };
    VariantValue output;
    return Invoke(m_impl->m_service.Get(), L"DeletePinhole", args, output.m_value, m_impl->m_error);
}

/** @brief 最後のエラーを取得します。 @return エラーの説明です。 */
// 内部状態に保存したエラー文字列をコピーして返します。
std::string UpnpIPv6PinholeMapper::GetLastError() const { return m_impl->m_error; }

/** @brief 発見したルーターの表示名を取得します。 @return 表示名です。 */
// 探索で保存したルーター名をコピーして返します。
std::string UpnpIPv6PinholeMapper::GetRouterName() const { return m_impl->m_routerName; }
