#include "12-Network/Serializer/RejectSerializer.h"
#include <filesystem>
#include "12-Network/NetworkProtocol.h"
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include "06-World/GameWorld.h"
#include "HKGameShared/World/Simulation.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/World/GameCollisionLayers.h"
#include "HKGameShared/World/AmmoTuning.h"
#include "HKGameShared/Physics/PlayerBody.h"
#include "HKGameShared/Network/ProjectileSerializer.h"
#include "HKGameShared/Network/PlayerCommandSerializer.h"
#include "12-Network/Packet/PacketHeaderSerializer.h"
#include "12-Network/Serializer/ByteWriter.h"
#include "12-Network/Serializer/HandshakeSerializer.h"
#include "12-Network/Serializer/ConnectionControlSerializer.h"
#include "11-Component/01-Collider/02-Cube/CubeCollider3DComponent.h"

namespace
{
    void Require(bool ok, const char* message)
    {
        if (!ok) { throw std::runtime_error(message); }
    }

    void Fixture(const std::filesystem::path& directory, const char* name, const ByteWriter& writer)
    {
        std::ofstream output(directory / name, std::ios::binary);
        const auto& bytes = writer.GetBuffer();
        output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        Require(output.good(), "fixture write failed");
    }
}

int main(int argc, char** argv)
{
    try
    {
        const std::vector<std::uint8_t> rejectBytes{1, 0, 26, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
        RejectMessage rejection;
        Require(RejectSerializer::Read(rejectBytes, rejection), "reject decode");
        Require(rejection.serverVersion == 26, "reject version endian");
        Require(rejection.serverFingerprint == 0x1122334455667788ULL, "reject fingerprint endian");
        for (std::size_t size = 0; size < rejectBytes.size(); ++size)
        {
            Require(!RejectSerializer::Read(std::span<const std::uint8_t>(rejectBytes).first(size), rejection), "truncated reject accepted");
        }
        auto badReject = rejectBytes;
        badReject.push_back(0);
        Require(!RejectSerializer::Read(badReject, rejection), "trailing reject accepted");
        badReject = rejectBytes;
        // 高遅延は既知の拒否理由なので、次の未定義値で拒否を確認します。
        badReject[0] = static_cast<std::uint8_t>(REJECT_REASON::HIGH_LATENCY) + 1;
        Require(!RejectSerializer::Read(badReject, rejection), "unknown reject accepted");
        if (argc == 2)
        {
            const std::filesystem::path directory(argv[1]);
            std::filesystem::create_directories(directory);
            PlayerCommand command;
            command.m_clientId = 2;
            command.m_commandSequence = 7;
            command.m_tick = 10;
            command.m_moveX = .25f;
            command.m_moveZ = -.5f;
            command.m_aimYawDegrees = 90;
            command.m_aimPitchDegrees = 12;
            command.m_attack = true;
            command.m_viewDelayTicks = 2.5f;
            command.m_matchInputEpoch = 1;
            ByteWriter input;
            Require(PlayerCommandSerializer::WriteBatch(input, {&command, 1}), "input encode");
            Fixture(directory, "input-batch.bin", input);
            Handshake join;
            join.m_protocolVersion = NetworkProtocol::PROTOCOL_VERSION;
            join.m_userName = "Player";
            for (std::size_t index = 0; index < 16; ++index)
            {
                join.m_userId.m_bytes[index] = static_cast<std::uint8_t>(index + 1);
            }
            join.m_isGuest = true;
            join.m_connectionNonce = 0x0102030405060708ULL;
            ByteWriter joinBytes;
            Require(HandshakeSerializer::Write(joinBytes, join), "join encode");
            Fixture(directory, "join.bin", joinBytes);
            ByteWriter ackBytes;
            Require(HandshakeSerializer::WriteAck(ackBytes, {2, 100, "Player", 0x1122334455667788ULL, 0x0102030405060708ULL}), "ack encode");
            Fixture(directory, "join-ack.bin", ackBytes);
            ByteWriter settings;
            Require(ConnectionControlSerializer::WriteRuntimeNetworkSettings(settings, {1,3,100,2.5f}), "settings encode");
            Fixture(directory, "settings.bin", settings);
            ByteWriter pong;
            Require(ConnectionControlSerializer::WritePingPong(pong, {12345,100}), "pong encode");
            Fixture(directory, "pong.bin", pong);
            ByteWriter packet;
            Require(PacketHeaderSerializer::Write(packet, {PACKET_TYPE::PONG, 8, 0x1234}), "header encode");
            packet.WriteBytes(pong.GetBuffer());
            Fixture(directory, "packet.bin", packet);
        }
        std::cout << "PASS: current connection/input/framing C++ wire fixtures\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
