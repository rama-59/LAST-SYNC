#pragma once
#include "HKGameShared/World/Map/MapDownloadCache.h"
#include "HKGameShared/World/Map/MapDataSerializer.h"
#include "HKGameShared/World/Map/MapData.h"
#include <fstream>
#include <chrono>
#include <stdexcept>
#include <iostream>

// ファイル名・サイズ・ハッシュ・パース・モデル・体格とLRUを、一時キャッシュだけで検証します。
inline void RunMapDownloadCacheTests()
{
    using namespace MapDownloadCache;
    const auto require=[](bool value) { if(!value) { throw std::runtime_error("map cache validation failed"); } };
    require(Hash("")=="e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    require(Hash("abc")=="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    require(Hash(std::string(1000000,'a'))=="cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    const auto directory=std::filesystem::absolute("build-lobby/MapCacheTests")/std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    require(std::filesystem::create_directories(directory));
    const auto make=[](const std::string& name) {return "HKMAP 1\nmap_name \""+name+"\"\nobject \"spawn\" PlayerSpawn 0 1 0 0 0 0 1 1 1 1 1 1\n";};
    const auto manifestFor=[&](const std::string& bytes) {MapData map;require(MapDataSerializer::ParseDownloaded(bytes,map));return Manifest{map.m_name,Hash(bytes),static_cast<std::uint32_t>(bytes.size()),CalculateMapFingerprint(map),{}};};
    auto bytes=make("../../outside");auto manifest=manifestFor(bytes);
    std::string path,error;
    auto bad=manifest;bad.sha256=std::string(64,'0');require(!Commit(bytes,bad,path,error,directory));require(std::filesystem::is_empty(directory));
    bad=manifest;++bad.fingerprint;require(!Commit(bytes,bad,path,error,directory));require(std::filesystem::is_empty(directory));
    bad=manifest;bad.models={"Data/Models/MissingSyntheticModel.fbx"};require(!ValidateManifest(bad,error));require(!Commit(bytes,bad,path,error,directory));require(std::filesystem::is_empty(directory));
    bad=manifest;bad.models={"Data/Models/../../outside.fbx"};require(!ValidateManifest(bad,error));
    bad=manifest;bad.size=MAX_BYTES+1;require(!Commit(std::string(MAX_BYTES+1,'x'),bad,path,error,directory));
    bad=manifest;const auto invalid=std::string("HKMAP 5\ninvalid");bad.size=static_cast<std::uint32_t>(invalid.size());bad.sha256=Hash(invalid);require(!Commit(invalid,bad,path,error,directory));require(std::filesystem::is_empty(directory));
    MapData map;std::string many="HKMAP 1 map_name \"large\" ";for(int i=0;i<1025;++i){many+="object \"s\" PlayerSpawn 0 1 0 0 0 0 1 1 1 1 1 1 ";}require(!MapDataSerializer::ParseDownloaded(many,map));
    require(Commit(bytes,manifest,path,error,directory));
    require(std::filesystem::path(path).filename()==manifest.sha256+".hkmap");require(Find(manifest.fingerprint,directory)==path);
    {std::ofstream corrupt(path,std::ios::binary);corrupt<<"HKMAP invalid";}
    require(Find(manifest.fingerprint,directory).empty());
    require(!Commit(bytes,manifest,path,error,directory)); // 壊れた既存ファイルを黙って上書きしません。
    const auto lru=directory/"lru";
    for(int i=0;i<18;++i){bytes=make("map"+std::to_string(i));manifest=manifestFor(bytes);require(Commit(bytes,manifest,path,error,lru));}
    std::size_t count=0;for(const auto& file:std::filesystem::directory_iterator(lru)){if(file.path().extension()==".hkmap"){++count;}}
    require(count==16);require(!Find(manifest.fingerprint,lru).empty());
    std::cout<<"PASS map cache SHA256, bounds, validation, atomic failure, traversal name, models, fingerprint, revalidation and LRU\n";
}
