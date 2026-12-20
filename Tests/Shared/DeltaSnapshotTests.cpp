#include "12-Network/SocketPlatform.h"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>
#include "HKGameShared/Network/DeltaSnapshotStream.h"
#include "HKGameShared/Network/PlayerCommandSerializer.h"
#include "HKClientRuntime/Network/Connection/ClientConnection.h"
#include "12-Network/UDPTransport/UdpTransport.h"
#include "12-Network/Reliable/ReliableTransport.h"
#include "12-Network/LossyTransport.h"
#include "12-Network/Serializer/HandshakeSerializer.h"
using namespace DeltaSnapshotStream;
namespace
{
void Require(bool valid, const char* message) { if (!valid) throw std::runtime_error(message); }
std::vector<std::uint8_t> Load(const std::filesystem::path& dir, const char* file)
{
    std::ifstream input(dir / file, std::ios::binary); Require(input.good(), file);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Save(const std::filesystem::path& dir, const char* file, const ByteWriter& writer)
{
    std::ofstream output(dir / file, std::ios::binary); const auto& bytes = writer.GetBuffer();
    output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); Require(output.good(), "write fixture");
}
// 通常ページが先着・欠落しても、初回姿勢を差分基準にせず、可視期間をまたいで再利用しない。
void CheckCurrentAnchor(const std::filesystem::path& dir)
{
    const auto definitions = Load(dir, "definitions.bin"), entry = Load(dir, "current-entry.bin");
    const auto p0 = Load(dir, "page0.bin"), p1 = Load(dir, "page1.bin"), delta = Load(dir, "delta.bin");
    for (bool pageFirst : {false, true})
    {
        auto receiver = std::make_unique<Receiver>();
        receiver->Reset(0x0102030405060708ULL, 2);
        WorldSnapshot world;
        std::vector<PlayerScore> scores;
        Require(receiver->Definitions(definitions), "legacy definitions");
        if (pageFirst)
        {
            Require(receiver->Snapshot(p0) && receiver->TakeSnapshot(world, scores)
                && world.m_players.size() == 1, "legacy spawn anchor exposed");
            // 同じ適用Tickの旧形式が先に届いた場合も、対応要求後の補足で表示を開始する。
            auto legacy = entry;
            legacy[0] = LEGACY_DEFINITION_FORMAT;
            Require(receiver->Definitions(legacy) && receiver->TakeSnapshot(world, scores)
                && world.m_players.size() == 1, "unconfirmed format exposed");
            auto wrongObject = entry;
            wrongObject[16] ^= 1;
            Require(receiver->Definitions(wrongObject) && !receiver->TakeSnapshot(world, scores), "different object upgraded");
        }
        Require(receiver->Definitions(entry), "current entry");
        if (!pageFirst)
        {
            Require(!receiver->TakeSnapshot(world, scores), "entry advanced world clock");
            Require(receiver->Snapshot(p0), "missing own page");
        }
        Require(receiver->TakeSnapshot(world, scores) && world.m_players.size() == 2
            && std::abs(world.m_players[1].m_position.x + 4.25f) < 0.001f, "no early display");
        Require(!receiver->Snapshot(delta), "anchor used as a delta baseline");
        ByteWriter ack;
        receiver->AppendAck(ack);
        Require(ack.GetBuffer().size() == 15 && ack.GetBuffer().back() == 0, "anchor generated page ACK");
        Require(receiver->Snapshot(p1) && receiver->Snapshot(delta) && receiver->Definitions(entry)
            && receiver->TakeSnapshot(world, scores) && std::abs(world.m_players[1].m_position.x + 3.98f) < 0.001f,
            "repeated entry overwrote regular pose");
        Require(receiver->Definitions(Load(dir, "leave.bin")) && receiver->Definitions(entry)
            && receiver->TakeSnapshot(world, scores) && world.m_players.size() == 1, "late entry revived target");
        Require(receiver->Definitions(Load(dir, "current-reentry.bin")) && receiver->TakeSnapshot(world, scores)
            && world.m_players.size() == 1, "future reentry displayed early");
        Page next;
        Require(ReadPage(p0, next), "read own page");
        next.tick = 105;
        Require(receiver->Snapshot(next) && receiver->TakeSnapshot(world, scores) && world.m_players.size() == 2
            && std::abs(world.m_players[1].m_position.x - 6.25f) < 0.001f, "wrong reentry pose");
        Require(!receiver->Snapshot(p1), "old visibility page accepted");
        ++next.tick;
        ++next.epoch;
        Require(receiver->Snapshot(next) && receiver->Definitions(Load(dir, "current-reentry.bin"))
            && receiver->TakeSnapshot(world, scores) && world.m_players.size() == 1, "old epoch anchor revived");
    }
    std::cout << "PASS current anchors, both arrival orders, ACK isolation, visibility and epoch changes\n";
}

// Goで生成したパケットを復元し、旧形式との互換性と差分同期を検証する。
void Golden(const std::filesystem::path& dir)
{
    CheckCurrentAnchor(dir);
    const auto definitions = Load(dir,"definitions.bin"), meta = Load(dir,"metadata.bin"), p0 = Load(dir,"page0.bin"), p1 = Load(dir,"page1.bin"), delta = Load(dir,"delta.bin");
    Page page; Require(ReadPage(p0,page),"decode page"); Require(page.stream==0x0102030405060708ULL && page.tick==100 && page.records.size()==1,"header endian");
    for (const auto* bytes : {&p0,&p1,&delta})
    {
        for (std::size_t cut=0;cut<bytes->size();++cut) Require(!ReadPage(std::span(*bytes).first(cut),page),"truncated page accepted");
        auto trailing=*bytes; trailing.push_back(0); Require(!ReadPage(trailing,page),"trailing page accepted");
    }
    std::vector<Definition> parsedDefinitions;
    for(std::size_t cut=0;cut<definitions.size();++cut) Require(!ReadDefinitions(std::span(definitions).first(cut),parsedDefinitions),"truncated definition accepted");
    std::vector<Metadata> parsedMetadata;
    for(std::size_t cut=0;cut<meta.size();++cut) Require(!ReadMetadata(std::span(meta).first(cut),parsedMetadata),"truncated meta accepted");
    auto malformed=p0; malformed[0]=1; Require(!ReadPage(malformed,page),"old format accepted");
    malformed=p0;malformed[22]=4;Require(!ReadPage(malformed,page),"oversized page number");
    malformed=p0;malformed[10]=6;Require(!ReadPage(malformed,page),"invalid flags");
    malformed=p0;malformed[24]=0x81;malformed.insert(malformed.begin()+25,0);Require(!ReadPage(malformed,page),"overlong varint");
    malformed.assign(PAYLOAD_BUDGET+1,0);Require(!ReadPage(malformed,page),"oversized page");
    auto receiver=std::make_unique<Receiver>();receiver->Reset(0x0102030405060708ULL,2);
    Require(!receiver->Snapshot(p0)&&receiver->NeedsDefinitions(),"missing definitions recovery not requested");
    Require(receiver->Definitions(definitions)&&receiver->MetadataPacket(meta),"definition/meta apply");
    Require(!receiver->NeedsDefinitions(), "legacy server must not trigger identity recovery");
    const auto identities = Load(dir, "identities.bin");
    for (std::size_t cut = 0; cut < identities.size(); ++cut)
        Require(!receiver->IdentitiesPacket(std::span(identities).first(cut)), "truncated identities accepted");
    // 名前対応を確認した後は、欠けている名前だけ既存の再取得経路で復旧します。
    auto nameRecovery = std::make_unique<Receiver>();
    nameRecovery->Reset(0x0102030405060708ULL, 2);
    Require(nameRecovery->Definitions(definitions) && !nameRecovery->NeedsDefinitions(), "legacy identity fallback");
    Require(nameRecovery->IdentitiesPacket(Load(dir, "identity-update.bin")) && nameRecovery->NeedsDefinitions(), "partial identity recovery");
    Require(nameRecovery->IdentitiesPacket(identities) && !nameRecovery->NeedsDefinitions(), "complete identity recovery");
    Require(receiver->IdentitiesPacket(identities), "identities apply");
    Require(receiver->GetPlayerDisplayName(2) == "Player 日本語" && receiver->GetPlayerDisplayName(3) == "Other", "names were not mapped to their players");
    Require(receiver->IdentitiesPacket(Load(dir, "identity-update.bin")) && receiver->GetPlayerDisplayName(3) == "Updated 日本語", "late identity update missing");
    Require(receiver->IdentitiesPacket(identities) && receiver->GetPlayerDisplayName(3) == "Updated 日本語", "stale name overwrote new name");
    Require(!receiver->Snapshot(delta)&&!receiver->NeedsDefinitions(),"baseline loss must not flood definitions");
    Require(receiver->Snapshot(p0),"full page0");
    WorldSnapshot world;std::vector<PlayerScore> scores;
    Require(receiver->TakeSnapshot(world,scores)&&world.m_players.size()==1&&scores.size()==3,"own + AOI independent scores");
    Require(world.m_players[0].m_crouchStep == 12 && world.m_players[0].m_isCrouching && !world.m_players[0].m_isSprinting, "own crouch");
    Require(world.m_players[0].m_hp==87&&world.m_players[0].m_currentAmmo==18,"own HUD");
    Require(std::abs(world.m_players[0].m_position.x-1.001f)<0.0001f,"own millimeter resolution");
    Require(receiver->Snapshot(p1)&&receiver->TakeSnapshot(world,scores)&&world.m_players.size()==2,"same tick page lost");
    Require(world.m_players[1].m_isSprinting && !world.m_players[1].m_isCrouching, "remote sprint");
    Require(receiver->Snapshot(p1),"duplicate page rejected");
    malformed=p1;malformed[6]^=1;Require(!receiver->Snapshot(malformed),"conflicting duplicate accepted");
    Require(receiver->Snapshot(delta)&&receiver->TakeSnapshot(world,scores),"delta restore");
    Require(!world.m_players[1].m_isSprinting && world.m_players[1].m_isCrouching
        && world.m_players[1].m_crouchStep == 6, "partial crouch delta");
    Require(world.m_tick==103&&std::abs(world.m_players[1].m_position.x+3.98f)<0.001f,"exact integer baseline");
    PlayerCommand command;command.m_clientId=2;command.m_commandSequence=104;command.m_tick=103;command.m_matchInputEpoch=7;
    command.m_crouch=true;command.m_sprint=true;
    ByteWriter writer;Require(PlayerCommandSerializer::WriteBatch(writer,std::vector<PlayerCommand>{command}),"command encode");receiver->AppendAck(writer);Save(dir,"cpp-command.bin",writer);
    ShotTraceMessage trace;Require(receiver->Trace(Load(dir,"trace.bin"),trace)&&trace.m_shooterClientId==3&&trace.m_shotId==17,"trace identity");
    std::vector<Event> events;Require(SplitEvents(Load(dir,"bundled.bin"),page,events)&&events.size()==1,"snapshot events");
    auto bundle=Load(dir,"bundled.bin");bundle.back()|=128;Require(!SplitEvents(bundle,page,events),"partial bundle applied");
    Require(receiver->Definitions(Load(dir,"leave.bin")),"leave");
    Require(receiver->GetPlayerDisplayName(3).empty(), "AOI leave name visible");
    Require(!receiver->Snapshot(p1),"retired visibility revived");
    Require(receiver->TakeSnapshot(world,scores)&&world.m_players.size()==1&&scores.size()==3,"AOI leave removes model but retains global scores");
    Require(receiver->Definitions(Load(dir,"reenter.bin")),"reenter");
    Require(receiver->GetPlayerDisplayName(3) == "Updated 日本語", "AOI reentry lost name");
    Require(!receiver->Snapshot(delta),"old AOI baseline accepted");
    Require(receiver->Definitions(Load(dir,"retire.bin"))&&receiver->TakeSnapshot(world,scores)&&scores.size()==2,"retired generation left ghost score");
    Require(receiver->IdentitiesPacket(identities) && receiver->GetPlayerDisplayName(3).empty(), "old generation revived name");
    receiver->Reset(99,2);Require(receiver->Definitions(definitions)&&!receiver->Snapshot(p0),"cross connection stream accepted");
    Require(!receiver->IdentitiesPacket(identities) && receiver->GetPlayerDisplayName(2).empty(), "old connection name accepted");
    receiver->Reset(0x0102030405060708ULL,2);
    Require(receiver->IdentitiesPacket(identities) && receiver->Definitions(definitions) && receiver->GetPlayerDisplayName(3) == "Other", "identity before definition lost");
    HandshakeAck ack;auto join=Load(dir,"join.bin");Require(HandshakeSerializer::ReadAck(join,ack)&&ack.m_snapshotStreamId==0x0102030405060708ULL,"join extension");
    join.resize(join.size()-9);Require(!HandshakeSerializer::ReadAck(join,ack),"v26 join accepted");
    Require(TickAfter(0,0xffffffffU)&&!TickAfter(0x80000000U,0),"tick wrap");
    receiver->Reset(0x0102030405060708ULL,2);Require(receiver->Definitions(Load(dir,"wrap-definitions.bin")),"wrap definitions");
    for(unsigned i=0;i<4;++i) {const auto name="wrap-"+std::to_string(i)+".bin";Require(receiver->Snapshot(Load(dir,name.c_str())),"receiver wrap delta");}
    Require(receiver->TakeSnapshot(world,scores)&&world.m_tick==1&&world.m_players[0].m_lastProcessedCommandSequence==65537,"tick or sequence wrap stalled");
    Require(receiver->Snapshot(Load(dir,"wrap-epoch.bin")),"new epoch full failed");
    Require(!receiver->Snapshot(Load(dir,"wrap-3.bin")),"old epoch resurrected");
    std::cout<<"PASS v33 golden, malformed, paging, exact baseline, AOI, metadata, names, stream, ACK, trace\n";
}
struct Client
{
    std::unique_ptr<ReliableTransport> transport;
    std::unique_ptr<ClientConnection> connection;
    std::unique_ptr<Receiver> receiver=std::make_unique<Receiver>();
    WorldSnapshot snapshot;std::vector<PlayerScore> scores;
    std::uint32_t sequence=0;unsigned snapshots=0,traces=0,invalid=0;float startX=0;bool hasStart=false;
    bool dropFirstDefinitions = false;
    bool identityRequested = false;
    bool requestAnchors = true;
    unsigned currentEntries = 0;
    std::size_t receivedBytes = 0;
    std::chrono::steady_clock::time_point lastRequest{};
    // 仮想遅延をReliable層の下へ挿入し、定義の受領確認にも同じ遅延をかける。
    explicit Client(std::uint16_t port, std::uint16_t version = NetworkProtocol::PROTOCOL_VERSION, int rttMs = 0)
    {
        auto udp=std::make_unique<UdpTransport>(0);Require(udp->BindLoopback(0)&&udp->Connect(1,"127.0.0.1",port),"UDP connect");
        auto delayed = std::make_unique<LossyTransport>(std::move(udp));
        delayed->SetRoundTripDelay(std::chrono::milliseconds{rttMs});
        transport=std::make_unique<ReliableTransport>(std::move(delayed));
        connection=std::make_unique<ClientConnection>(*transport,1,version);connection->StartConnecting();
    }
    // 実クライアントと同じ要求を送り、定義・通常ページの受理を検証する。
    void Message(PACKET_TYPE type,std::span<const std::uint8_t> payload)
    {
        receivedBytes += payload.size();
        if(type==PACKET_TYPE::HANDSHAKE_ACK)
        {
            if (connection->HandlePacket(1,type,payload))
            {
                receiver->Reset(connection->GetSnapshotStreamId(),connection->GetClientId());
                if (requestAnchors)
                {
                    ByteWriter request;
                    WriteCurrentAnchorRequest(request, receiver->Stream());
                    transport->Send(1, PACKET_TYPE::ENTITY_DEFINITIONS, DELIVERY_MODE::RELIABLE, request.GetBuffer());
                }
            }
            return;
        }
        if(type==PACKET_TYPE::REJECT) {connection->HandlePacket(1,type,payload);return;}
        if(connection->GetState()!=CLIENT_CONNECTION_STATE::CONNECTED) return;
        bool valid=true;
        switch(type)
        {
        case PACKET_TYPE::ENTITY_DEFINITIONS:
            if (dropFirstDefinitions) { dropFirstDefinitions = false; break; }
            valid = receiver->Definitions(payload);
            if (valid && payload.front() == CURRENT_ANCHOR_FORMAT) ++currentEntries;
            break;
        case PACKET_TYPE::PLAYER_METADATA:valid=receiver->MetadataPacket(payload);break;
        case PACKET_TYPE::PLAYER_IDENTITY:valid=receiver->IdentitiesPacket(payload);break;
        case PACKET_TYPE::QUANTIZED_SNAPSHOT:(void)receiver->Snapshot(payload);break; // in-flight definition changes can invalidate a page
        case PACKET_TYPE::SNAPSHOT_EVENTS:
        case PACKET_TYPE::COMBAT_EVENTS:
        {
            std::vector<Event> events;std::uint32_t tick=0;Page page;
            if(type==PACKET_TYPE::SNAPSHOT_EVENTS) {valid=SplitEvents(payload,page,events);if(valid&&!receiver->Snapshot(page))return;}
            else valid=ReadEvents(payload,tick,events);
            if(valid) for(const auto& event:events) Message(event.type,event.payload);break;
        }
        case PACKET_TYPE::QUANTIZED_SHOT_TRACE:{ShotTraceMessage trace;if(receiver->Trace(payload,trace))++traces;break;}
        case PACKET_TYPE::PONG:connection->HandlePong(1,payload);break;
        case PACKET_TYPE::DISCONNECT:connection->HandleDisconnect(1,payload);break;
        default:break;
        }
        if(!valid)++invalid;else connection->NotifyValidServerPacket();
    }
    // 1フレームの受信処理と移動・視線入力を行う。計測時は戦闘イベントを発生させない。
    void Step(float move, float yaw = 0, bool combat = true, bool crouch = false, bool sprint = false)
    {
        transport->PollReceive([&](ClientId,const NetworkEndpoint&,PACKET_TYPE type,std::span<const std::uint8_t> payload){Message(type,payload);});
        const auto now=std::chrono::steady_clock::now();
        if(receiver->NeedsDefinitions()&&now-lastRequest>=std::chrono::seconds{1})
        {
            const std::array<std::uint8_t,1> request{1};transport->Send(1,PACKET_TYPE::SNAPSHOT_BASELINE_REQUEST,DELIVERY_MODE::UNRELIABLE,request);
            receiver->DefinitionRequestSent();lastRequest=now;
        }
        if(receiver->TakeSnapshot(snapshot,scores))
        {
            ++snapshots;connection->NotifyWorldSnapshot(snapshot.m_tick);
            if(!hasStart&&snapshot.m_isMatchStarted) for(const auto& player:snapshot.m_players) if(player.m_clientIdValue==connection->GetClientId()){startX=player.m_position.x;hasStart=true;}
        }
        connection->Update(std::chrono::microseconds{16667});transport->Update(std::chrono::microseconds{16667});
        if(connection->GetState()!=CLIENT_CONNECTION_STATE::CONNECTED)return;
        if (!identityRequested)
        {
            const auto stream = connection->GetSnapshotStreamId();
            ByteWriter request;
            request.WriteUInt8(1);
            request.WriteUInt32(static_cast<std::uint32_t>(stream >> 32));
            request.WriteUInt32(static_cast<std::uint32_t>(stream));
            transport->Send(1, PACKET_TYPE::PLAYER_IDENTITY, DELIVERY_MODE::UNRELIABLE, request.GetBuffer());
            identityRequested = true;
        }
        PlayerCommand command;command.m_clientId=connection->GetClientId();command.m_tick=connection->GetEstimatedServerTick();command.m_commandSequence=++sequence;
        command.m_matchInputEpoch=snapshot.m_matchInputEpoch;command.m_moveX=move;command.m_aimYawDegrees=yaw;
        command.m_crouch=crouch;command.m_sprint=sprint;
        command.m_attack=combat && sequence%12==0;command.m_reload=combat && sequence%180==0;
        ByteWriter writer;Require(PlayerCommandSerializer::WriteBatch(writer,std::vector<PlayerCommand>{command}),"encode input");receiver->AppendAck(writer);
        transport->Send(1,PACKET_TYPE::PLAYER_COMMAND,DELIVERY_MODE::UNRELIABLE,writer.GetBuffer());
    }
};
// 平坦なcompact配置で相手を+Xへ移動させ、振り向きから表示用Snapshotと次の位置までを測る。
// サーバーは -auto-start=2 -aoi-near-enter=0 -aoi-near-exit=0 -aoi-linger-ticks=0 で起動する。
void MeasureEntry(std::uint16_t port, int rttMs, bool fast)
{
    using Clock = std::chrono::steady_clock;
    Client observer(port, NetworkProtocol::PROTOCOL_VERSION, rttMs), target(port);
    observer.requestAnchors = fast;
    auto next = Clock::now();
    // 観測者を固定し、移動中の相手だけを視野へ出し入れする。
    const auto step = [&](float yaw)
    {
        observer.Step(0, yaw, false);
        const auto received = Clock::now();
        target.Step(1, 0, false);
        next += std::chrono::microseconds{16667};
        std::this_thread::sleep_until(next);
        return received;
    };
    for (int i = 0; i < 120; ++i) step(-90);
    Require(observer.hasStart && target.hasStart, "match did not start");
    for (int trial = 0; trial < 3; ++trial)
    {
        for (int i = 0; i < 36; ++i) step(-90);
        Require(observer.snapshot.m_players.size() == 1, "target still in view");
        const auto bytes = observer.receivedBytes;
        const auto entries = observer.currentEntries;
        const auto begin = Clock::now();
        double first = -1, held = -1;
        float x = 0, jump = 0;
        for (int i = 0; i < 48; ++i)
        {
            const double elapsed = std::chrono::duration<double, std::milli>(step(90) - begin).count();
            for (const auto& player : observer.snapshot.m_players)
            {
                if (player.m_clientIdValue == observer.connection->GetClientId()) continue;
                if (first < 0) { first = elapsed; x = player.m_position.x; }
                else if (held < 0 && player.m_position.x != x)
                {
                    held = elapsed - first;
                    jump = player.m_position.x - x;
                }
            }
        }
        Require(first >= 0 && held >= 0 && jump > 0 && !observer.invalid, "missing entry or forward movement");
        Require((observer.currentEntries > entries) == fast, "unexpected definition format");
        std::cout << "RTT=" << rttMs << " fast=" << fast << " trial=" << trial
            << " first_ms=" << first << " held_ms=" << held << " step_m=" << jump
            << " payload_bytes=" << observer.receivedBytes - bytes << '\n';
    }
}

// 複数接続の実UDP経路で初回同期、受領確認、再接続を検証する。
void Integration(std::uint16_t port,unsigned count)
{
    Require(count==2||count==3,"integration count 2 or 3");std::vector<std::unique_ptr<Client>> clients;
    for(unsigned i=0;i<count;++i) clients.push_back(std::make_unique<Client>(port));
    clients[0]->dropFirstDefinitions = true; // Model pre-handshake reliable delivery being consumed before runtime admission.
    const auto begin=std::chrono::steady_clock::now();auto next=begin;
    std::vector<bool> sawBoth(count);
    for(unsigned frame=0;frame<420;++frame)
    {
        // 自分と相手の姿勢が同じ時点で届くことを、実際のUDP経路で確認します。
        const bool active = frame >= 120 && frame < 200;
        for(unsigned i=0;i<count;++i)
        {
            clients[i]->Step(i==0?0.35f:(i==1?-0.35f:0), 0, true, active && i==0, active && i==1);
            bool crouching = false, sprinting = false;
            for (const auto& player : clients[i]->snapshot.m_players)
            {
                if (player.m_clientIdValue == clients[0]->connection->GetClientId()) crouching = player.m_isCrouching;
                if (player.m_clientIdValue == clients[1]->connection->GetClientId()) sprinting = player.m_isSprinting;
            }
            if (crouching && sprinting) sawBoth[i] = true;
        }
        next+=std::chrono::microseconds{16667};std::this_thread::sleep_until(next);
    }
    std::set<ClientId> ids;
    for(unsigned i=0;i<count;++i)
    {
        Require(sawBoth[i], "movement modes not replicated");
        auto& c=*clients[i];Require(c.connection->GetState()==CLIENT_CONNECTION_STATE::CONNECTED&&c.snapshots>40&&c.invalid==0,"live C++ receiver failed");
        Require(ids.insert(c.connection->GetClientId()).second,"identity collision");Require(c.snapshot.m_players.size()==count,"mutual visibility");
        bool own=false;for(const auto& player:c.snapshot.m_players) if(player.m_clientIdValue==c.connection->GetClientId())
        {
            own=true;Require(player.m_lastProcessedCommandSequence>250,"command ACK stalled");
            const float dx=player.m_position.x-c.startX;
            Require(i==0?dx>0.2f:(i==1?dx< -0.2f:std::abs(dx)<0.1f),"movement ownership/direction");
        }
        Require(own,"own player missing");
        for (const auto& player : c.snapshot.m_players) Require(!c.receiver->GetPlayerDisplayName(player.m_clientIdValue).empty(), "live player name missing");
        std::cout<<"Client "<<c.connection->GetClientId()<<" snapshots="<<c.snapshots<<" players="<<c.snapshot.m_players.size()<<" traces="<<c.traces<<" invalid="<<c.invalid<<'\n';
        c.connection->Disconnect(DISCONNECT_REASON::CLIENT_SHUTDOWN,true);
    }
    // A new transport/connection must receive a fresh stream and a new identity.
    const auto previousStream=clients[0]->connection->GetSnapshotStreamId();
    clients.clear();
    auto reconnected=std::make_unique<Client>(port);
    for(unsigned frame=0;frame<90;++frame) {reconnected->Step(0);std::this_thread::sleep_for(std::chrono::milliseconds{17});}
    Require(reconnected->connection->GetState()==CLIENT_CONNECTION_STATE::CONNECTED&&reconnected->snapshots>10,"reconnect failed");
    Require(reconnected->connection->GetSnapshotStreamId()!=previousStream&&!ids.contains(reconnected->connection->GetClientId()),"reconnect reused session identity");
    auto obsolete=std::make_unique<Client>(port,32);
    for(unsigned frame=0;frame<15;++frame) {obsolete->Step(0);reconnected->Step(0);std::this_thread::sleep_for(std::chrono::milliseconds{17});}
    Require(obsolete->connection->GetConnectFailureReason()==CONNECT_FAILURE_REASON::VERSION_MISMATCH,"v32 connection not rejected");
    Require(reconnected->snapshot.m_players.size()==1,"disconnect left ghost players");
    reconnected->connection->Disconnect(DISCONNECT_REASON::CLIENT_SHUTDOWN,true);
    std::cout<<"PASS "<<count<<" C++ clients / Go UDP movement, crouch, sprint, identity, disconnect/reconnect and v32 rejection\n";
}
}
int main(int argc,char** argv)
{
    try
    {
        if(argc==2)Golden(argv[1]);
        else if(argc==4&&std::string(argv[1])=="--udp")Integration(static_cast<std::uint16_t>(std::stoi(argv[2])),std::stoul(argv[3]));
        else if(argc==5&&std::string(argv[1])=="--aoi")MeasureEntry(static_cast<std::uint16_t>(std::stoi(argv[2])),std::stoi(argv[3]),std::stoi(argv[4])!=0);
        else throw std::runtime_error("usage: DeltaSnapshotTests FIXTURES | --udp PORT CLIENT_COUNT | --aoi PORT RTT_MS FAST");
        return 0;
    }
    catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
