#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include "HKGameShared/Network/CombatEventSerializer.h"
#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"
#include "12-Network/Serializer/ReliableBundleSerializer.h"

namespace
{
    void Require(bool valid, const char* message)
    {
        if (!valid)
        {
            throw std::runtime_error(message);
        }
    }

    void Save(const std::filesystem::path& directory, const char* name, const ByteWriter& writer)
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
        Require(argc == 2, "usage: GoNetworkCompatibility FIXTURE_DIRECTORY");
        const std::filesystem::path directory(argv[1]);
        Require(std::filesystem::is_directory(directory), "fixture directory missing");
        const std::vector<ReliableBundleEntry> entries{
            {1, PACKET_TYPE::RUNTIME_NETWORK_SETTINGS, {0, 0, 0, 1}},
            {2, PACKET_TYPE::PING, {1, 2, 3, 4, 5, 6, 7, 8}}};
        ByteWriter bundle;
        Require(ReliableBundleSerializer::Write(bundle, entries), "bundle encode failed");
        ReliableBundle restored;
        Require(ReliableBundleSerializer::Read(bundle.GetBuffer(), restored), "bundle decode failed");
        Save(directory, "reliable-bundle.bin", bundle);
        ByteWriter damage;
        Require(CombatEventSerializer::Write(damage, DamageAppliedMessage{42, 2, 3, {1, 2, 3}, 10}), "damage encode");
        Save(directory, "damage.bin", damage);
        ByteWriter kill;
        Require(CombatEventSerializer::Write(kill, PlayerKilledMessage{42, 2, 3, PLAYER_KILL_REASON::WEAPON}), "kill encode");
        Save(directory, "kill.bin", kill);
        std::cout << "PASS: C++ combat and Reliable fixtures\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
