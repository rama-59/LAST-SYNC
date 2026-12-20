// 【IPv4のUDPポートをルーターへ登録する流れ】
// ルーターの外側ポートから、このPCのLAN側IP・待受ポートへ転送する設定をUPnPで操作します。
// Startでワーカーを起動 → 既存設定の照会 → 再利用または追加 → 状態公開 → 停止要求を待って後片付け。
// 探索やHTTPは待ち時間があるためワーカーで行い、UIはGetStatusのコピーを読みます。
//
// 【所有権と停止】
// 同じ転送設定が既にあれば再利用しますが、この実行の所有物にはしません。
// 新規追加時は固有の説明文を付け、削除直前にも同じ説明文か照合して他の登録を消さないようにします。
// Stopは待機時間に上限があり、時間切れでも通信処理そのものが即時中断されたとは限りません。

#include "PortMappingService.h"

#include "LocalAddressQuery.h"
#include "NetworkAddressClassifier.h"
#include "UpnpPortMapper.h"
#include "01-Core/UserId.h"

#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <thread>
#include <atomic>
#include <stdexcept>

namespace
{
    enum class CLEANUP_RESULT : std::uint8_t
    {
        REMOVED,
        NOT_OWNED,
        FAILED,
    };
    /** @brief 所有確認用の実行固有説明文を作ります。 @return UPnP説明文です。 */
    // 有効な固有IDを生成して説明文に付け、生成に失敗した場合は例外にします。
    std::string CreateMappingDescription()
    {
        const UserId token = UserIdUtility::Create();
        if (!UserIdUtility::IsValid(token))
        {
            throw std::runtime_error("所有トークンを生成できませんでした。");
        }
        return "HKFrameWorkV2 Server " + UserIdUtility::ToString(token);
    }

    /** @brief 既存マッピングを再利用可能か確認します。 @param[in] _entry 照会結果です。 @param[in] _port 対象ポートです。 @param[in] _internalAddress 自LAN IPv4です。 @return 再利用可能ならtrueです。 */
    // 内外ポート・UDP・内部IPv4・有効状態が要求と一致するか比較します。
    bool IsReusable(const PortMappingEntry& _entry, std::uint16_t _port, const std::string& _internalAddress)
    {
        return _entry.m_externalPort == _port && _entry.m_internalPort == _port && _entry.m_protocol == "UDP"
            && _entry.m_internalAddress == _internalAddress && _entry.m_isEnabled;
    }

    /** @brief 自分が追加したままのマッピングだけを削除します。 @param[in] _mapper ワーカー専用マッパーです。 @param[in] _port 対象ポートです。 @param[in] _description 所有トークンです。 @param[in] _address 登録した内側IPv4です。 @return 削除結果です。 */
    // 現登録を再照会し、説明文と転送先が一致する場合だけ削除します。照会失敗や例外は失敗として返します。
    CLEANUP_RESULT RemoveOwnedMapping(IPortMapper& _mapper, std::uint16_t _port, const std::string& _description, const std::string& _address) noexcept
    {
        try
        {
            PortMappingEntry current;
            const PORT_MAPPING_LOOKUP_RESULT lookup = _mapper.FindExisting(_port, current);
            if (lookup == PORT_MAPPING_LOOKUP_RESULT::NOT_FOUND)
            {
                return CLEANUP_RESULT::REMOVED;
            }
            // 照会に失敗した状態で削除を推測実行しません。現在の登録が自分のものかを確認できないためです。
            if (lookup != PORT_MAPPING_LOOKUP_RESULT::FOUND)
            {
                return CLEANUP_RESULT::FAILED;
            }
            if (current.m_description != _description || !IsReusable(current, _port, _address))
            {
                return CLEANUP_RESULT::NOT_OWNED;
            }
            if (_mapper.Remove(_port))
            {
                return CLEANUP_RESULT::REMOVED;
            }
            return CLEANUP_RESULT::FAILED;
        }
        catch (...)
        {
            return CLEANUP_RESULT::FAILED;
        }
    }
}

// 停止待ちが期限切れになっても、ワーカーが共有状態を保持し続けられるようサービス本体から分離します。
struct PortMappingService::SharedState
{
    mutable std::mutex m_mutex;
    std::condition_variable m_doneCondition;
    PortMappingSnapshot m_snapshot;
    std::jthread m_worker;
    bool m_isDone = true;
    bool m_ownsMapping = false;
    bool m_isDetached = false;
};

// 標準のポート公開サービスを初期化します。
// UPnP マッパー生成と経路選択 IPv4 取得を既定の依存として設定します。
PortMappingService::PortMappingService()
    : PortMappingService([] { return std::make_unique<UpnpPortMapper>(); }, LocalAddressQuery::GetRouteSelectedIPv4)
{
}

// 指定された依存でポート公開サービスを初期化します。
// マッパー生成・IPv4取得関数を保持し、ワーカーと共有する状態を作ります。
PortMappingService::PortMappingService(PortMapperFactory _mapperFactory, LocalIPv4Supplier _localIPv4Supplier)
    : m_mapperFactory(std::move(_mapperFactory)), m_localIPv4Supplier(std::move(_localIPv4Supplier)), m_state(std::make_shared<SharedState>())
{
}

// ポート公開サービスを終了します。
// Stop を呼び、所有設定の後片付けを最大3秒待ちます。
PortMappingService::~PortMappingService()
{
    Stop(std::chrono::seconds(3));
}

/** @brief 今回だけのUDP公開をワーカーで開始します。 @param[in] _listenPort 実際の待受ポートです。 @return 開始できた場合trueです。 */
// 既存設定の再利用・競合・新規追加をワーカーで判定し、外側IPv4と結果を共有状態へ保存します。
// 停止要求後は、この実行が追加した設定だけを所有確認して削除します。
bool PortMappingService::Start(std::uint16_t _listenPort)
{
    const std::shared_ptr<SharedState> state = m_state;
    std::lock_guard lock(state->m_mutex);
    // 動作中のワーカーとの二重起動を防ぎ、前回の終了済みスレッドを回収します。
    if (!state->m_isDone)
    {
        return false;
    }
    if (state->m_worker.joinable())
    {
        state->m_worker.join();
    }
    state->m_isDone = false;
    state->m_ownsMapping = false;
    state->m_isDetached = false;
    state->m_snapshot = { PORT_MAPPING_STATUS::WORKING, {}, "UPnP ポート開放を確認しています。", false, false };
    // ワーカーには共有状態と必要な依存を値で渡します。サービス本体が先に破棄されてもthisを参照しません。
    const PortMapperFactory mapperFactory = m_mapperFactory;
    const LocalIPv4Supplier localSupplier = m_localIPv4Supplier;
    try
    {
    state->m_worker = std::jthread([state, mapperFactory, localSupplier, _listenPort](std::stop_token _stopToken) mutable
    {
        std::unique_ptr<IPortMapper> mapper;
        std::optional<std::string> localAddress;
        std::string description;
        try
        {
        // ルーターへの探索・HTTP通信とマッパーの破棄は、このワーカー内で行います。
        if (mapperFactory)
        {
            mapper = mapperFactory();
        }
        description = CreateMappingDescription();
        if (localSupplier)
        {
            localAddress = localSupplier();
        }
        PortMappingSnapshot snapshot;
        if (_stopToken.stop_requested())
        {
            snapshot = { PORT_MAPPING_STATUS::DISABLED, {}, "停止要求を受け取りました。" };
        }
        else if (!mapper || !localAddress)
        {
            snapshot = { PORT_MAPPING_STATUS::FAILED, {}, "LAN IPv4 または UPnP を初期化できませんでした。" };
        }
        else
        {
            // 同じUDPポートの現状を先に照会し、未登録・再利用可能・他用途との競合に分けます。
            PortMappingEntry existing;
            const PORT_MAPPING_LOOKUP_RESULT lookup = mapper->FindExisting(_listenPort, existing);
            if (lookup == PORT_MAPPING_LOOKUP_RESULT::UNAVAILABLE)
            {
                snapshot = { PORT_MAPPING_STATUS::NOT_FOUND, {}, "UPnP IGD が見つかりません。: " + mapper->GetLastError() };
            }
            else if (lookup == PORT_MAPPING_LOOKUP_RESULT::ERROR_VALUE)
            {
                snapshot = { PORT_MAPPING_STATUS::FAILED, {}, "既存マッピングを確認できないため変更しません。: " + mapper->GetLastError() };
            }
            else if (lookup == PORT_MAPPING_LOOKUP_RESULT::FOUND && !IsReusable(existing, _listenPort, *localAddress))
            {
                snapshot = { PORT_MAPPING_STATUS::CONFLICT, {}, "同じUDPポートは別用途で使用されています。" };
            }
            // 再利用した登録の所有権は取得しません。この実行で追加した登録だけを停止時に削除します。
            else if (lookup == PORT_MAPPING_LOOKUP_RESULT::FOUND)
            {
                snapshot = { PORT_MAPPING_STATUS::MAPPED, {}, "既存の同一マッピングを再利用しています。" };
            }
            else if (_stopToken.stop_requested())
            {
                snapshot = { PORT_MAPPING_STATUS::DISABLED, {}, "停止要求を受け取りました。" };
            }
            else
            {
                const PortMappingEntry requested{ _listenPort, _listenPort, *localAddress, "UDP", description, true };
                if (!mapper->Add(requested))
                {
                    const std::string addError = mapper->GetLastError();
                    // 応答だけ失われた場合に備え、同じ所有トークンの登録だけを再照会して片づけます。
                    const CLEANUP_RESULT cleanup = RemoveOwnedMapping(*mapper, _listenPort, description, *localAddress);
                    const char* cleanupMessage = " 自分の登録が残っていないことを確認しました。";
                    if (cleanup == CLEANUP_RESULT::FAILED)
                    {
                        cleanupMessage = " 登録結果を確認・削除できず、公開が残っている可能性があります。";
                    }
                    else if (cleanup == CLEANUP_RESULT::NOT_OWNED)
                    {
                        cleanupMessage = " 別の登録があるため変更しません。";
                    }
                    snapshot = { PORT_MAPPING_STATUS::FAILED, {}, "UPnP マッピング追加に失敗しました。: " + addError + cleanupMessage };
                }
                else
                {
                    state->m_ownsMapping = true;
                    snapshot = { PORT_MAPPING_STATUS::MAPPED, {}, "UPnP UDP マッピングを追加しました。" };
                }
            }

            // 公開設定に成功したら外側IPv4も取得し、表示用に非グローバルアドレスかを分類します。
            if (snapshot.m_status == PORT_MAPPING_STATUS::MAPPED)
            {
                if (const auto externalAddress = mapper->GetExternalIPv4())
                {
                    snapshot.m_externalIPv4 = *externalAddress;
                    snapshot.m_isExternalAddressNonGlobal = NetworkAddressClassifier::IsNonGlobal(NetworkAddressClassifier::Classify(*externalAddress));
                }
            }
        }

        // 通信結果を共有状態へまとめて公開し、UIには途中で組み立て中の情報を見せません。
        {
            std::lock_guard lock(state->m_mutex);
            snapshot.m_isStopping = _stopToken.stop_requested();
            state->m_snapshot = std::move(snapshot);
        }

        // 成功している間はマッパーをワーカーに保持します。Stop要求後だけ所有物を削除します。
        // 条件変数の待機中はMutexが解放されるため、UIの参照やRequestStopが同じMutexを取得できます。
        if (!_stopToken.stop_requested() && mapper)
        {
            std::unique_lock lock(state->m_mutex);
            if (state->m_snapshot.m_status == PORT_MAPPING_STATUS::MAPPED)
            {
                state->m_doneCondition.wait(lock, [&_stopToken] { return _stopToken.stop_requested(); });
            }
        }

        if (_stopToken.stop_requested() && state->m_ownsMapping && mapper)
        {
            // 削除直前に所有トークンを再照会し、他プロセスの置換を消しません。
            const CLEANUP_RESULT cleanup = RemoveOwnedMapping(*mapper, _listenPort, description, *localAddress);
            if (cleanup == CLEANUP_RESULT::REMOVED)
            {
                std::lock_guard lock(state->m_mutex);
                state->m_snapshot = { PORT_MAPPING_STATUS::DISABLED, {}, "この実行が追加したUPnPマッピングを削除しました。" };
            }
            else if (cleanup == CLEANUP_RESULT::FAILED)
            {
                std::lock_guard lock(state->m_mutex);
                state->m_snapshot = { PORT_MAPPING_STATUS::FAILED, {}, "所有マッピングを削除できませんでした。: " + mapper->GetLastError() };
            }
            else
            {
                std::lock_guard lock(state->m_mutex);
                state->m_snapshot.m_message = "所有確認に失敗したためマッピングを削除しません。";
            }
            state->m_ownsMapping = false;
        }
        else if (_stopToken.stop_requested() && mapper)
        {
            std::lock_guard lock(state->m_mutex);
            if (state->m_snapshot.m_status == PORT_MAPPING_STATUS::MAPPED)
            {
                state->m_snapshot.m_message = "既存マッピングを再利用したため削除しません。";
            }
        }
        // マッパーの破棄を終えてから完了フラグを公開し、Stopで待つ側へ通知します。
        mapper.reset();
        {
            std::lock_guard lock(state->m_mutex);
            state->m_snapshot.m_isStopping = false;
            state->m_isDone = true;
        }
        state->m_doneCondition.notify_all();
        }
        catch (const std::exception& exception)
        {
            // 例外時も所有する登録だけを後片付けし、削除失敗なら公開が残る可能性を状態に残します。
            CLEANUP_RESULT cleanup = CLEANUP_RESULT::NOT_OWNED;
            if (state->m_ownsMapping && mapper && localAddress)
            {
                cleanup = RemoveOwnedMapping(*mapper, _listenPort, description, *localAddress);
            }
            mapper.reset();
            std::lock_guard lock(state->m_mutex);
            const char* cleanupMessage = "";
            if (cleanup == CLEANUP_RESULT::FAILED)
            {
                cleanupMessage = "。所有マッピングが残っている可能性があります。";
            }
            state->m_snapshot = { PORT_MAPPING_STATUS::FAILED, {}, std::string("UPnP ワーカー例外: ") + exception.what()
                + cleanupMessage, false, false };
            state->m_isDone = true;
            state->m_doneCondition.notify_all();
        }
        catch (...)
        {
            // 例外時も所有する登録だけを後片付けし、削除失敗なら公開が残る可能性を状態に残します。
            CLEANUP_RESULT cleanup = CLEANUP_RESULT::NOT_OWNED;
            if (state->m_ownsMapping && mapper && localAddress)
            {
                cleanup = RemoveOwnedMapping(*mapper, _listenPort, description, *localAddress);
            }
            mapper.reset();
            std::lock_guard lock(state->m_mutex);
            const char* cleanupMessage = "";
            if (cleanup == CLEANUP_RESULT::FAILED)
            {
                cleanupMessage = "所有マッピングが残っている可能性があります。";
            }
            state->m_snapshot = { PORT_MAPPING_STATUS::FAILED, {}, std::string("UPnP ワーカーで不明な例外が発生しました。")
                + cleanupMessage, false, false };
            state->m_isDone = true;
            state->m_doneCondition.notify_all();
        }
    });
    }
    catch (const std::exception& exception)
    {
        state->m_isDone = true;
        state->m_snapshot = { PORT_MAPPING_STATUS::FAILED, {}, std::string("UPnPワーカーを開始できませんでした。: ") + exception.what() };
        return false;
    }
    return true;
}

// ワーカーへ非同期の停止を要求します。
// 停止フラグと表示を更新し、条件変数で待機中のワーカーを起こします。
void PortMappingService::RequestStop()
{
    const std::shared_ptr<SharedState> state = m_state;
    std::lock_guard lock(state->m_mutex);
    if (state->m_isDone || state->m_isDetached)
    {
        return;
    }
    // 停止要求だけでは条件変数の待機は解除されないため、要求を記録した後にnotify_allで起こします。
    state->m_worker.request_stop();
    state->m_snapshot.m_isStopping = true;
    state->m_snapshot.m_message = "UPnP の停止処理を待機しています。";
    state->m_doneCondition.notify_all();
}

/** @brief 公開の終了を要求して上限時間まで待機します。 @param[in] _maxWait 終了を待つ最大時間です。 */
// 停止要求後に完了を待ち、終了済みなら join、時間切れなら共有状態を保持したまま detach します。
void PortMappingService::Stop(std::chrono::milliseconds _maxWait)
{
    RequestStop();
    const std::shared_ptr<SharedState> state = m_state;
    {
        std::lock_guard detachedLock(state->m_mutex);
        if (state->m_isDetached)
        {
            return;
        }
    }
    std::unique_lock lock(state->m_mutex);
    const bool didFinish = state->m_doneCondition.wait_for(lock, _maxWait, [&state] { return state->m_isDone; });
    if (!state->m_worker.joinable())
    {
        return;
    }
    if (didFinish)
    {
        // 共有ロックを外してからスレッドを回収し、終了処理とロック取得が競合しないようにします。
        std::jthread worker = std::move(state->m_worker);
        lock.unlock();
        worker.join();
    }
    else
    {
        // 通信のタイムアウト待ちが続く場合は、共有状態を持つワーカーを分離して終了を妨げません。
        state->m_snapshot.m_isStopping = true;
        state->m_isDetached = true;
        state->m_worker.detach();
    }
}

// ワーカーが実行中か確認します。
// 共有状態をロックし、完了フラグの反転を返します。
bool PortMappingService::IsRunning() const
{
    std::lock_guard lock(m_state->m_mutex);
    return !m_state->m_isDone;
}

// 現在のポート公開状態を取得します。
// ロック中にコピーを取得し、UIがワーカーの更新中データを直接参照しないようにします。
PortMappingSnapshot PortMappingService::GetStatus() const
{
    std::lock_guard lock(m_state->m_mutex);
    return m_state->m_snapshot;
}
