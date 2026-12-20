#include "MapDownloadCache.h"
#include "MapData.h"
#include "MapDataSerializer.h"
#include "08-Platform/DataPathResolver.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <mutex>
#include <random>
#include <set>
#include <thread>
#include <stdexcept>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace
{
std::mutex cacheMutex;
// 同じDataを使う複数クライアント間でも確定とLRU削除を直列化します。ロックファイルは残しません。
class ProcessLock
{
public:
    // In: キャッシュディレクトリ。最大2秒で取得できなければ失敗として返します。
    explicit ProcessLock(const std::filesystem::path& directory)
    {
#ifdef _WIN32
        auto key=std::filesystem::weakly_canonical(directory).generic_string();
        std::transform(key.begin(),key.end(),key.begin(),[](unsigned char c){return c>='A'&&c<='Z'?static_cast<char>(c-'A'+'a'):static_cast<char>(c);});
        const auto name=std::string("Local\\HKMapCache-")+MapDownloadCache::Hash(key);
        handle=CreateMutexA(nullptr,FALSE,name.c_str());
        if(handle) { const auto result=WaitForSingleObject(handle,2000);acquired=result==WAIT_OBJECT_0 || result==WAIT_ABANDONED; }
#else
        handle=open(directory.c_str(),O_RDONLY|O_DIRECTORY);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(handle>=0 && std::chrono::steady_clock::now()<deadline)
        { if(flock(handle,LOCK_EX|LOCK_NB)==0){acquired=true;break;}std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
#endif
    }
    // 所有しているOSロックだけを解放します。
    ~ProcessLock()
    {
#ifdef _WIN32
        if(acquired){ReleaseMutex(handle);}if(handle){CloseHandle(handle);}
#else
        if(acquired){flock(handle,LOCK_UN);}if(handle>=0){close(handle);}
#endif
    }
    bool acquired=false;
private:
#ifdef _WIN32
    HANDLE handle=nullptr;
#else
    int handle=-1;
#endif
};
// ファイル名に使用できる小文字SHA-256だけを受理します。
bool IsHash(std::string_view text)
{
    return text.size()==64 && text.find_first_not_of("0123456789abcdef")==std::string_view::npos;
}
// 参照モデルはData/Models以下の既存ファイルに限定し、絶対パス・脱出・リンク経由の脱出を拒否します。
bool HasModel(const std::string& model)
{
    if (model.size()>192 || !model.starts_with("Data/Models/") || model.find("..")!=std::string::npos || model.find_first_of("\\:")!=std::string::npos) { return false; }
    for(unsigned char c:model) { if(c<32 || c==127) { return false; } }
    std::error_code ec;
    const auto base=std::filesystem::weakly_canonical(DataPathResolver::Resolve("Data/Models"),ec);
    if(ec) { return false; }
    const auto file=std::filesystem::canonical(DataPathResolver::Resolve(model),ec);
    if(ec) { return false; }
    const auto relative=file.lexically_relative(base);
    return !relative.empty() && !relative.is_absolute() && *relative.begin()!=".." && std::filesystem::is_regular_file(file,ec) && !ec;
}
// キャッシュ候補は正しいハッシュ名の通常ファイルだけを上限付きで列挙します。
std::vector<std::filesystem::path> Files(const std::filesystem::path& directory)
{
    std::vector<std::filesystem::path> result;
    std::error_code ec;
    if(std::filesystem::is_symlink(directory,ec)) { return result; }
    ec.clear();
    std::filesystem::directory_iterator iterator(directory,ec),end;
    std::size_t count=0;
    for(;!ec && iterator!=end && count<256;iterator.increment(ec),++count)
    {
        const auto path=iterator->path();
        if(path.extension()==".hkmap" && IsHash(path.stem().string()) && !iterator->is_symlink(ec) && iterator->is_regular_file(ec) && !ec) { result.push_back(path); }
    }
    if(!ec && iterator!=end) { throw std::runtime_error("cache directory entry limit"); }
    return result;
}
// 全体の確保前にサイズを検査し、途中読取りやファイル名ハッシュ違いを拒否します。
bool Read(const std::filesystem::path& path, std::string& bytes, MapData& map)
{
    std::error_code ec;
    const auto size=std::filesystem::file_size(path,ec);
    if(ec || size==0 || size>MapDownloadCache::MAX_BYTES || std::filesystem::is_symlink(path,ec)) { return false; }
    std::ifstream input(path,std::ios::binary);
    bytes.resize(static_cast<std::size_t>(size));
    if(!input.read(bytes.data(),static_cast<std::streamsize>(size)) || input.peek()!=std::char_traits<char>::eof()) { return false; }
    if(MapDownloadCache::Hash(bytes)!=path.stem().string() || !MapDataSerializer::ParseDownloaded(bytes,map)) { return false; }
    for(const auto& object:map.m_objects) { if(object.m_type==MAP_OBJECT_TYPE::MODEL && !HasModel(object.m_modelPath)) { return false; } }
    return true;
}
// 検証済みファイルの使用時刻を更新し、最大16件を超えた古いキャッシュだけを削除します。
void TouchAndTrim(const std::filesystem::path& selected, const std::filesystem::path& directory)
{
    std::error_code ec;
    std::filesystem::last_write_time(selected,std::filesystem::file_time_type::clock::now(),ec);
    auto files=Files(directory);
    std::sort(files.begin(),files.end(),[](const auto& a,const auto& b)
    {
        std::error_code first,second;
        return std::filesystem::last_write_time(a,first)<std::filesystem::last_write_time(b,second);
    });
    auto remaining=files.size();
    for(const auto& file:files)
    {
        if(remaining<=16) { break; }
        if(file==selected) { continue; }
        if(std::filesystem::remove(file,ec)) { --remaining; }
    }
}
}

// exeと同じDataを優先する既存規則から、配布専用の保存先を決定します。
std::filesystem::path MapDownloadCache::Directory() { return DataPathResolver::Resolve("Data/Maps/Downloaded"); }

// マニフェストだけでモデルの欠落を先に検出し、モデル配布へ進めません。
bool MapDownloadCache::ValidateManifest(const Manifest& manifest,std::string& error)
{
    error="マップ情報が不正です。";
    if(manifest.size==0 || manifest.size>MAX_BYTES || manifest.fingerprint==0 || !IsHash(manifest.sha256) || manifest.name.empty() || manifest.name.size()>96 || manifest.models.size()>16) { return false; }
    for(unsigned char c:manifest.name) { if(c<32 || c==127) { return false; } }
    for(const auto& model:manifest.models) { if(!HasModel(model)) { error="必要なモデルがクライアントにありません。クライアントを更新してください。"; return false; } }
    error.clear();return true;
}

// 検証に成功するまでディスクへ書かず、専用一時ディレクトリから同一ボリュームrenameで確定します。
bool MapDownloadCache::Commit(std::string_view bytes,const Manifest& manifest,std::string& path,std::string& error,const std::filesystem::path& directory) try
{
    path.clear();
    if(!ValidateManifest(manifest,error)) { return false; }
    error="取得したマップの検証に失敗しました。";
    MapData map;
    if(bytes.size()!=manifest.size || Hash(bytes)!=manifest.sha256 || !MapDataSerializer::ParseDownloaded(bytes,map)) { return false; }
    std::set<std::string> models;
    for(const auto& object:map.m_objects)
    {
        if(object.m_type==MAP_OBJECT_TYPE::MODEL)
        { if(!HasModel(object.m_modelPath)) { error="必要なモデルがクライアントにありません。";return false; } models.insert(object.m_modelPath); }
    }
    if(models!=std::set<std::string>(manifest.models.begin(),manifest.models.end())) { return false; }
    if(CalculateMapFingerprint(map)!=manifest.fingerprint) { error="サーバーとマップまたはプレイヤー体格設定が異なります。クライアントを更新してください。";return false; }
    std::lock_guard lock(cacheMutex);
    std::error_code ec;
    if(std::filesystem::is_symlink(directory,ec)) { return false; }
    ec.clear();std::filesystem::create_directories(directory,ec);if(ec) { return false; }
    ProcessLock processLock(directory);if(!processLock.acquired){return false;}
    (void)Files(directory); // 既存ディレクトリが上限外なら新規ファイルを確定しません。
    const auto target=directory/(manifest.sha256+".hkmap");
    if(std::filesystem::exists(target,ec))
    {
        std::string cached;MapData verified;
        if(!Read(target,cached,verified) || cached!=bytes) { return false; }
    }
    else
    {
        std::random_device random;
        const auto staging=directory/(manifest.sha256+".stage-"+std::to_string(random())+"-"+std::to_string(random()));
        if(!std::filesystem::create_directory(staging,ec) || ec) { return false; }
        const auto temporary=staging/"map.tmp";
        bool written=false;
        { std::ofstream output(temporary,std::ios::binary);output.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));output.close();written=!output.fail(); }
        if(written)
        {
            std::filesystem::rename(temporary,target,ec);written=!ec;
            if(!written)
            {
                // 別クライアントが同じハッシュを先に確定した場合だけ成功と判定します。
                std::string cached;MapData verified;
                written=Read(target,cached,verified) && cached==bytes && CalculateMapFingerprint(verified)==manifest.fingerprint;
            }
        }
        std::error_code cleanup;std::filesystem::remove(temporary,cleanup);std::filesystem::remove(staging,cleanup);
        if(!written) { return false; }
    }
    TouchAndTrim(target,directory);path=target.string();error.clear();return true;
}
catch(...) { path.clear();error="マップの保存に失敗しました。";return false; }

// キャッシュを信頼済み扱いせず、毎回内容とローカル体格を再照合します。
std::string MapDownloadCache::Find(std::uint64_t fingerprint,const std::filesystem::path& directory) try
{
    if(fingerprint==0) { return {}; }
    std::lock_guard lock(cacheMutex);
    ProcessLock processLock(directory);if(!processLock.acquired){return {};}
    for(const auto& path:Files(directory))
    {
        MapData map;std::string bytes;
        if(Read(path,bytes,map) && CalculateMapFingerprint(map)==fingerprint)
        { TouchAndTrim(path,directory);return path.string(); }
    }
    return {};
}
catch(...) { return {}; }
