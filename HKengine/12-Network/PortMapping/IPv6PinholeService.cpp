// 【IPv6ピンホールの管理】
// ピンホールは、ルーターのIPv6ファイアウォールで指定したUDP通信を通すための期限付きの穴です。
// Probeは対応状況の確認だけ、StartはローカルIPv6を確認して追加し、期限前に更新を繰り返します。
// IPv4のアドレス変換とは異なり、このPCのグローバルIPv6と待受ポートを対象にします。
//
// 【状態と期限】
// Activeはルーターの設定に成功した状態で、インターネットから接続できたことを確認した状態ではありません。
// 所有するPinholeIdとExpiresAtを管理し、失効したIDを再利用・削除しないようにします。
// UI用Snapshotの読み書きだけをロックし、時間のかかるルーター操作はロックを外して行います。

#include "IPv6PinholeService.h"

#include "LocalAddressQuery.h"
#include "UpnpIPv6PinholeMapper.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace
{
    constexpr std::uint32_t LEASE_SECONDS = 120;

    /** @brief 現在もローカルにあるグローバル IPv6 と一致するか確認します。 @param[in] _address 対象IPv6です。 @return 一致すればtrueです。 */
    // 指定IPv6と現在の候補一覧を数値形式に変換し、アドレスのバイト列を比較します。
    bool IsCurrentGlobalIPv6(const std::string& _address)
    {
        IN6_ADDR requested{};
        if (InetPtonA(AF_INET6, _address.c_str(), &requested) != 1)
        {
            return false;
        }
        for (const GlobalIPv6Address& current : LocalAddressQuery::GetGlobalIPv6Addresses())
        {
            IN6_ADDR candidate{};
            if (InetPtonA(AF_INET6, current.m_address.c_str(), &candidate) != 1)
            {
                continue;
            }
            if (std::memcmp(&requested, &candidate, sizeof(requested)) == 0)
            {
                return true;
            }
        }
        return false;
    }

    /** @brief 検出結果を画面表示状態へ変換します。 @param[in] _availability ルーターの結果です。 @return 表示状態です。 */
    // 利用可否の各値を表示状態へ対応付け、無効・操作禁止・未知の値は Failed にします。
    IPV6_PINHOLE_STATUS ToStatus(IPV6_PINHOLE_AVAILABILITY _availability)
    {
        switch (_availability)
        {
        case IPV6_PINHOLE_AVAILABILITY::READY: return IPV6_PINHOLE_STATUS::SUPPORTED;
        case IPV6_PINHOLE_AVAILABILITY::NOT_FOUND: return IPV6_PINHOLE_STATUS::NOT_FOUND;
        case IPV6_PINHOLE_AVAILABILITY::UNSUPPORTED: return IPV6_PINHOLE_STATUS::UNSUPPORTED;
        case IPV6_PINHOLE_AVAILABILITY::FIREWALL_DISABLED:
        case IPV6_PINHOLE_AVAILABILITY::NOT_ALLOWED: return IPV6_PINHOLE_STATUS::FAILED;
        case IPV6_PINHOLE_AVAILABILITY::FAILED: return IPV6_PINHOLE_STATUS::FAILED;
        }
        return IPV6_PINHOLE_STATUS::FAILED;
    }

    /** @brief 検出結果の詳細を利用者向けに返します。 @param[in] _availability ルーターの結果です。 @return 説明です。 */
    // 利用可否ごとに対応済み・未検出・非対応・操作禁止などの固定メッセージを選びます。
    std::string AvailabilityMessage(IPV6_PINHOLE_AVAILABILITY _availability)
    {
        switch (_availability)
        {
        case IPV6_PINHOLE_AVAILABILITY::READY: return "IPv6 ピンホールに対応しています。公開は開始していません。";
        case IPV6_PINHOLE_AVAILABILITY::NOT_FOUND: return "IPv6 ピンホール対応ルーターが見つかりません。";
        case IPV6_PINHOLE_AVAILABILITY::UNSUPPORTED: return "ルーターが IPv6 ピンホールに対応していません。";
        case IPV6_PINHOLE_AVAILABILITY::FIREWALL_DISABLED: return "ルーターの IPv6 ファイアウォールが無効です。";
        case IPV6_PINHOLE_AVAILABILITY::NOT_ALLOWED: return "ルーターが IPv6 ピンホールの操作を許可していません。";
        case IPV6_PINHOLE_AVAILABILITY::FAILED: return "IPv6 ピンホールの検出に失敗しました。";
        }
        return "IPv6 ピンホールの検出結果を判定できません。";
    }
}

struct IPv6PinholeService::SharedState
{
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    std::jthread m_worker;
    IPv6PinholeSnapshot m_snapshot;
    std::chrono::steady_clock::time_point m_expiresAt{};
    bool m_isDone = true;
    bool m_isDetached = false;
};

/** @brief 既定依存を設定します。 */
// UPnP マッパー生成と、現在のグローバル IPv6 を照合する関数を設定します。
IPv6PinholeService::IPv6PinholeService()
    : IPv6PinholeService([] { return std::make_unique<UpnpIPv6PinholeMapper>(); }, IsCurrentGlobalIPv6)
{
}

/** @brief 注入された依存を保持します。 */
// 依存関数と共有状態を保持し、更新間隔を1ms以上に補正します。時刻取得が空なら単調時計を使います。
IPv6PinholeService::IPv6PinholeService(MapperFactory _mapperFactory, LocalAddressValidator _addressValidator,
    std::chrono::milliseconds _renewalInterval, NowProvider _nowProvider)
    : m_mapperFactory(std::move(_mapperFactory)), m_addressValidator(std::move(_addressValidator)),
      m_renewalInterval((std::max)(_renewalInterval, std::chrono::milliseconds(1))),
      // 共有状態を作る前に時刻取得関数を確定します。初期化順と例外の発生順を保つため、ここで分岐します。
      m_nowProvider([&_nowProvider]() -> NowProvider
      {
          if (_nowProvider)
          {
              return std::move(_nowProvider);
          }
          // 空の関数は呼べないため、指定がない場合だけ単調時計を使います。
          return NowProvider{ [] { return std::chrono::steady_clock::now(); } };
      }()),
      m_state(std::make_shared<SharedState>())
{
}

/** @brief 停止を待ち、ブロック中なら共有状態を保持するワーカーを分離します。 */
// Stop を呼び、ピンホールの後片付けを最大3秒待ちます。
IPv6PinholeService::~IPv6PinholeService()
{
    Stop();
}

/** @brief 読み取り専用の検出をワーカーへ渡します。 */
// Launch を検出専用モードで呼び、ピンホールを追加せず対応状況を調べます。
bool IPv6PinholeService::Probe()
{
    return Launch({}, 0, true);
}

/** @brief 明示された UDP 公開をワーカーへ渡します。 */
// IPv6 が空またはポートが0なら拒否し、それ以外は公開モードで Launch を呼びます。
bool IPv6PinholeService::Start(const std::string& _localIPv6, std::uint16_t _port)
{
    if (_localIPv6.empty() || _port == 0)
    {
        return false;
    }
    return Launch(_localIPv6, _port, false);
}

/** @brief ワーカーを起動して、その生存期間を共有状態に閉じ込めます。 */
// 探索結果を公開し、公開モードではIPv6を確認してピンホールを追加・定期更新します。
// 停止・失敗時は有効期限内の所有IDを削除し、完了状態を通知します。
bool IPv6PinholeService::Launch(std::string _address, std::uint16_t _port, bool _isProbe)
{
    const std::shared_ptr<SharedState> state = m_state;
    std::lock_guard lock(state->m_mutex);
    // 動作中は起動を拒否し、終了済みワーカーを回収してから表示状態と期限を初期化します。
    if (!state->m_isDone)
    {
        return false;
    }
    if (state->m_worker.joinable())
    {
        state->m_worker.join();
    }
    state->m_isDone = false;
    state->m_isDetached = false;
    state->m_expiresAt = {};
    state->m_snapshot = {};
    state->m_snapshot.m_status = IPV6_PINHOLE_STATUS::WORKING;
    state->m_snapshot.m_internalAddress = _address;
    state->m_snapshot.m_internalPort = _port;
    if (_isProbe)
    {
        state->m_snapshot.m_message = "IPv6 ピンホール対応を確認しています。";
    }
    else
    {
        state->m_snapshot.m_message = "IPv6 ピンホールを準備しています。";
    }
    // ワーカーに必要な依存をコピーし、サービス本体の寿命に依存せず処理を継続できるようにします。
    const MapperFactory factory = m_mapperFactory;
    const LocalAddressValidator validator = m_addressValidator;
    const std::chrono::milliseconds interval = m_renewalInterval;
    const NowProvider now = m_nowProvider;

    try
    {
        // マッパーの生成から破棄までをこのワーカー内に限定します。
        state->m_worker = std::jthread([state, factory, validator, interval, now, address = std::move(_address), _port, _isProbe]
            (std::stop_token _stopToken)
        {
            std::unique_ptr<IIPv6PinholeMapper> mapper;
            std::optional<std::uint16_t> ownedId;
            bool addInProgress = false;
            std::chrono::steady_clock::time_point expiresAt{};
            IPv6PinholeSnapshot snapshot;
            snapshot.m_internalAddress = address;
            snapshot.m_internalPort = _port;

            // 状態の更新は短いロックだけで行います。
            const auto publish = [&state, &_stopToken](const IPv6PinholeSnapshot& _value, std::chrono::steady_clock::time_point _expiry = {})
            {
                std::lock_guard lock(state->m_mutex);
                state->m_snapshot = _value;
                state->m_snapshot.m_isStopping = _stopToken.stop_requested();
                state->m_expiresAt = _expiry;
                state->m_condition.notify_all();
            };
            // 期限内の自分の ID だけを一度削除します。
            const auto cleanup = [&mapper, &ownedId, &expiresAt, &snapshot, &now]()
            {
                if (!ownedId)
                {
                    return;
                }
                // リース失効後はルーターが同じIDを再利用し得るため、古い所有IDで削除を要求しません。
                if (now() >= expiresAt)
                {
                    snapshot.m_message += " リース期限が過ぎたため、ID を削除しません。";
                    ownedId.reset();
                    return;
                }
                const std::uint16_t id = *ownedId;
                ownedId.reset();
                try
                {
                    if (!mapper->Remove(id))
                    {
                        snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                        snapshot.m_message += " ピンホールを削除できませんでした。残りのリース期間中は公開が続く可能性があります。: " + mapper->GetLastError();
                    }
                }
                catch (...)
                {
                    snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                    snapshot.m_message += " ピンホール削除中に例外が発生しました。残りのリース期間中は公開が続く可能性があります。";
                }
            };

            try
            {
                if (factory)
                {
                    mapper = factory();
                }
                if (!mapper)
                {
                    throw std::runtime_error("IPv6 マッパーを生成できませんでした。");
                }
                // まず対応状況を照会し、ルーター名・利用可否・エラーを表示用の状態へ変換します。
                const IPV6_PINHOLE_AVAILABILITY availability = mapper->Discover();
                snapshot.m_routerName = mapper->GetRouterName();
                snapshot.m_status = ToStatus(availability);
                snapshot.m_message = AvailabilityMessage(availability);
                if (availability == IPV6_PINHOLE_AVAILABILITY::FAILED)
                {
                    snapshot.m_message += " " + mapper->GetLastError();
                }
                if (_stopToken.stop_requested())
                {
                    snapshot.m_status = IPV6_PINHOLE_STATUS::DISABLED;
                    snapshot.m_message = "検出後に停止しました。";
                }
                // 調査だけのProbeでは追加処理へ進みません。公開開始のStartで、対応確認も済んだ場合だけ追加します。
                else if (!_isProbe && availability == IPV6_PINHOLE_AVAILABILITY::READY)
                {
                    // 公開直前に指定IPv6がこのPCにまだ存在することを確認します。
                    if (!validator || !validator(address))
                    {
                        snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                        snapshot.m_message = "指定したグローバル IPv6 が現在のローカルアドレスにありません。";
                    }
                    else if (!_stopToken.stop_requested())
                    {
                        const IPv6PinholeRequest request{ address, _port, LEASE_SECONDS };
                        // 応答までの通信時間もリースを消費し得るため、期限は要求開始時刻から保守的に計算します。
                        const auto addStartedAt = now();
                        addInProgress = true;
                        const std::optional<std::uint16_t> addedId = mapper->Add(request);
                        addInProgress = false;
                        if (!addedId)
                        {
                            snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                            snapshot.m_message = "IPv6 ピンホールの追加結果を確認できませんでした。ID が不明なため削除できず、残りのリース期間中は公開が続く可能性があります。: " + mapper->GetLastError();
                        }
                        else
                        {
                            ownedId = addedId;
                            expiresAt = addStartedAt + std::chrono::seconds(LEASE_SECONDS);
                            snapshot.m_pinholeId = addedId;
                            if (now() >= expiresAt)
                            {
                                snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                                snapshot.m_message = "追加応答前にリース期限が過ぎました。ID を再利用しません。";
                            }
                            else
                            {
                                snapshot.m_status = IPV6_PINHOLE_STATUS::ACTIVE;
                                snapshot.m_message = "IPv6 UDP ピンホールを設定しました。外部からの接続成功は未確認です。";
                                publish(snapshot, expiresAt);
                                // 期限更新の間隔だけ待機し、停止要求が来た場合は待機を解除して削除へ進みます。
                                while (!_stopToken.stop_requested())
                                {
                                    std::unique_lock waitLock(state->m_mutex);
                                    const bool stopped = state->m_condition.wait_for(waitLock, interval,
                                        [&_stopToken] { return _stopToken.stop_requested(); });
                                    // ルーターへの通信中にUIの状態参照や停止要求を妨げないよう、共有ロックを先に解放します。
                                    waitLock.unlock();
                                    if (stopped || _stopToken.stop_requested())
                                    {
                                        break;
                                    }
                                    if (now() >= expiresAt)
                                    {
                                        snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                                        snapshot.m_message = "IPv6 ピンホールのリースが期限切れです。";
                                        break;
                                    }
                                    // PCのIPv6が変わった場合、古いIP向けの穴を延長せず更新を止めて後片付けへ進みます。
                                    if (!validator(address))
                                    {
                                        snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                                        snapshot.m_message = "ローカル IPv6 が消えたため、更新を中止しました。";
                                        break;
                                    }
                                    const auto updateStartedAt = now();
                                    if (!mapper->Update(*ownedId, LEASE_SECONDS))
                                    {
                                        snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                                        snapshot.m_message = "IPv6 ピンホールの更新に失敗しました。: " + mapper->GetLastError();
                                        break;
                                    }
                                    // 更新応答が成功しても旧期限を越えたIDは継続利用せず、所有関係が不明な状態を避けます。
                                    if (now() >= expiresAt
                                        || now() >= updateStartedAt + std::chrono::seconds(LEASE_SECONDS))
                                    {
                                        snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                                        snapshot.m_message = "更新中に既知のリース期限を過ぎました。ID を再利用しません。";
                                        break;
                                    }
                                    expiresAt = updateStartedAt + std::chrono::seconds(LEASE_SECONDS);
                                    publish(snapshot, expiresAt);
                                }
                            }
                        }
                    }
                }
            }
            catch (const std::exception& exception)
            {
                snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                snapshot.m_message = std::string("IPv6 ピンホール処理で例外が発生しました。: ") + exception.what();
                if (addInProgress && !ownedId)
                {
                    snapshot.m_message += " 追加結果のIDが不明なため削除できず、残りのリース期間中は公開が続く可能性があります。";
                }
            }
            catch (...)
            {
                snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
                snapshot.m_message = "IPv6 ピンホール処理で不明な例外が発生しました。";
                if (addInProgress && !ownedId)
                {
                    snapshot.m_message += " 追加結果のIDが不明なため削除できず、残りのリース期間中は公開が続く可能性があります。";
                }
            }

            // 失敗時は削除待ちに入る前に状態を公開し、所有IDが残っていれば後片付けします。
            if (ownedId && snapshot.m_status == IPV6_PINHOLE_STATUS::FAILED)
            {
                publish(snapshot, expiresAt);
            }
            if (ownedId)
            {
                if (_stopToken.stop_requested() && snapshot.m_status == IPV6_PINHOLE_STATUS::ACTIVE)
                {
                    snapshot.m_status = IPV6_PINHOLE_STATUS::DISABLED;
                    snapshot.m_message = "IPv6 ピンホールを停止しました。";
                }
                cleanup();
            }
            // 所有IDとマッパーを手放してから終了を公開し、待機中のStopを起こします。
            snapshot.m_pinholeId.reset();
            snapshot.m_isStopping = false;
            mapper.reset();
            {
                std::lock_guard doneLock(state->m_mutex);
                state->m_snapshot = std::move(snapshot);
                state->m_expiresAt = {};
                state->m_isDone = true;
            }
            state->m_condition.notify_all();
        });
    }
    catch (const std::exception& exception)
    {
        state->m_isDone = true;
        state->m_snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
        state->m_snapshot.m_message = std::string("IPv6 ワーカーを開始できませんでした。: ") + exception.what();
        return false;
    }
    return true;
}

/** @brief ワーカーに中断を要求します。 */
// 停止要求を記録して表示を停止中にし、条件変数でワーカーの待機を解除します。
void IPv6PinholeService::RequestStop()
{
    const std::shared_ptr<SharedState> state = m_state;
    std::lock_guard lock(state->m_mutex);
    if (state->m_isDone)
    {
        return;
    }
    state->m_worker.request_stop();
    state->m_snapshot.m_isStopping = true;
    state->m_condition.notify_all();
}

/** @brief 最大待機時間まで終了を待ち、ブロック中なら安全に分離します。 */
// 停止要求後に完了を待ち、完了時は join、時間切れ時は共有状態を保持して detach します。
void IPv6PinholeService::Stop(std::chrono::milliseconds _maxWait)
{
    RequestStop();
    const std::shared_ptr<SharedState> state = m_state;
    std::unique_lock lock(state->m_mutex);
    if (state->m_isDetached)
    {
        return;
    }
    const bool finished = state->m_condition.wait_for(lock, (std::max)(_maxWait, std::chrono::milliseconds(0)),
        [&state] { return state->m_isDone; });
    if (!state->m_worker.joinable())
    {
        return;
    }
    if (finished)
    {
        // 完了済みワーカーを共有状態から取り出し、ロックを外した状態でjoinします。
        std::jthread worker = std::move(state->m_worker);
        lock.unlock();
        worker.join();
    }
    else
    {
        state->m_snapshot.m_isStopping = true;
        if (state->m_snapshot.m_status == IPV6_PINHOLE_STATUS::ACTIVE)
        {
            state->m_snapshot.m_message = "停止を待機中です。残りのリース期間中は公開が続く可能性があります。";
        }
        // 待機上限を越えたら共有状態を保持したワーカーを分離し、呼び出し元の停止待ちを終えます。
        state->m_isDetached = true;
        state->m_worker.detach();
    }
}

/** @brief 実行状態を返します。 */
// 共有状態をロックし、ワーカーが未完了なら true を返します。
bool IPv6PinholeService::IsRunning() const
{
    std::lock_guard lock(m_state->m_mutex);
    return !m_state->m_isDone;
}

/** @brief 期限切れを Active と表示しない状態のコピーを返します。 */
// ロック中に状態をコピーし、既知の期限を過ぎた Active は Failed にしてIDを除いて返します。
IPv6PinholeSnapshot IPv6PinholeService::GetStatus() const
{
    std::lock_guard lock(m_state->m_mutex);
    IPv6PinholeSnapshot snapshot = m_state->m_snapshot;
    // ワーカーが通信待ちで状態更新できなくても、既知の期限が過ぎた設定をUIへActiveとして返しません。
    if (snapshot.m_status == IPV6_PINHOLE_STATUS::ACTIVE && m_nowProvider() >= m_state->m_expiresAt)
    {
        snapshot.m_status = IPV6_PINHOLE_STATUS::FAILED;
        snapshot.m_pinholeId.reset();
        snapshot.m_message = "IPv6 ピンホールの既知のリース期限が過ぎました。";
    }
    return snapshot;
}
