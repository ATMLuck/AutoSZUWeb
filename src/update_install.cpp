#include "update.h"
#include "build_version.h"
#include "config.h"
#include "file_path.h"
#include "single_instance.h"
#include "update_manifest.h"
#include <nlohmann/json.hpp>
#include <chrono>
#include <ctime>
#include <fstream>
#include <memory>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace Update {
fs::path Directory()
{
    const auto root = GetUsersFolderPath();
    if (root.empty()) throw std::runtime_error("无法确定用户数据目录");
    return root/"AutoSZUWeb"/"updates";
}
fs::path MaintenanceLock() { return Directory().parent_path()/"maintenance.lock"; }

std::unique_ptr<Runtime::SingleInstanceGuard> WaitForMaintenance()
{
    for (int i = 0; i < 100; ++i) {
        auto lock = std::make_unique<Runtime::SingleInstanceGuard>(MaintenanceLock());
        if (lock->IsPrimary()) return lock;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return {};
}

void Log(const std::string& message)
{
    std::error_code ec;
    auto dir = Directory().parent_path()/"logs";
    fs::create_directories(dir, ec);
    std::ofstream(dir/"update.log", std::ios::app) << std::time(nullptr) << " " << message << '\n';
}

std::string ReadSmall(const fs::path& path, size_t limit)
{
    const auto n = fs::file_size(path);
    if (n > limit) throw std::runtime_error("更新元数据过大");
    std::string bytes(static_cast<size_t>(n), '\0');
    std::ifstream in(path, std::ios::binary);
    if (!in.read(bytes.data(), bytes.size())) throw std::runtime_error("无法读取更新元数据");
    return bytes;
}

void WriteAtomic(const fs::path& path, const std::string& bytes)
{
    auto temp = path;
    temp += ".tmp";
    std::ofstream out(temp, std::ios::binary|std::ios::trunc);
    out.write(bytes.data(), bytes.size());
    out.close();
    if (!out) throw std::runtime_error("无法写入更新状态");
#ifdef _WIN32
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::system_error(GetLastError(), std::system_category(), "更新状态写入失败");
#else
    const int fd = open(temp.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) throw std::system_error(errno,std::generic_category(),"打开更新记录失败");
    const int syncError = fsync(fd) == 0 ? 0 : errno;
    close(fd);
    if (syncError) throw std::system_error(syncError,std::generic_category(),"同步更新记录失败");
    fs::rename(temp, path);
    const int parent = open(path.parent_path().c_str(), O_RDONLY | O_CLOEXEC);
    if (parent >= 0) { fsync(parent); close(parent); }
#endif
}

static Asset Requested()
{
    auto dir = Directory();
    return VerifyManifest(ReadSmall(dir/"manifest",32768), ReadSmall(dir/"signature",64),
                          Build::UpdateKey, ReadSmall(dir/"request",64), Platform::Name());
}

bool TrialIsExpected()
{
    const auto dir = Directory();
    return fs::exists(dir/"pending") && Requested().version == Build::Version &&
           Platform::InstalledVersion() == Build::Version && !fs::exists(dir/"healthy");
}

void ConfirmStartup()
{
    if (!TrialIsExpected()) throw std::runtime_error("更新事务已失效");
    WriteAtomic(Directory()/"healthy", Build::Version);
}

bool RecoverAtStartup()
{
    if (!fs::exists(Directory()/"pending")) return false;
    if (fs::u8path(ReadSmall(Directory()/"target", 65536)) != Platform::Target())
        throw std::runtime_error("另一个安装位置有未完成更新，请从原位置启动恢复");
    Platform::StartHelper(true);
    return true;
}

static void WaitForResident()
{
    for (int i = 0; i < 360; ++i) {
        Runtime::SingleInstanceGuard probe(Directory().parent_path()/"AutoSZUWeb.instance.lock");
        if (probe.IsPrimary()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    throw std::runtime_error("等待旧实例退出超时");
}

static void Cleanup(const fs::path& work)
{
    auto dir = Directory();
    // Remove the journal last. A second recovery can finish an interrupted cleanup.
    Platform::DisarmRecovery();
    fs::remove_all(work);
    fs::remove(dir/"pending");
    for (auto name : {"request","ready","healthy","target","payload.part","manifest","signature"}) {
        std::error_code ignored;
        fs::remove(dir/name, ignored);
    }
}

int Apply(bool recovering)
{
    bool restart = false;
    try {
        auto lock = WaitForMaintenance();
        if (!lock) return 1;
        auto dir = Directory();
        if (recovering && !fs::exists(dir/"pending")) return 0;
        auto asset = Requested();
        auto work = Platform::Target().parent_path()/(".AutoSZUWeb-update-"+asset.sha256);
        auto staged = work/"candidate.app";
        auto backup = work/"previous";
        std::string old;
        bool ownsWork = false;
        try {
            if (recovering) {
                if (fs::u8path(ReadSmall(dir/"target",65536)) != Platform::Target())
                    throw std::runtime_error("恢复路径与原安装不符");
                old = ReadSmall(dir/"pending",64);
                ParseVersion(old);
                if (Platform::InstalledVersion() == old) {
                    WriteAtomic(dir/"failed","v"+asset.version);
                    Cleanup(work);
                    restart = true;
                } else if (Platform::InstalledVersion() != asset.version) {
                    Platform::Restore(backup);
                    WriteAtomic(dir/"failed","v"+asset.version);
                    Cleanup(work);
                    restart = true;
                }
            } else {
                old = Platform::InstalledVersion();
                if (fs::exists(dir/"pending") || ParseVersion(asset.version) <= ParseVersion(old) ||
                    !Config::ReadAutoAuthEnabled(GetConfigPath()))
                    throw std::runtime_error("更新已取消或版本已安装");
                if (fs::file_size(dir/"payload.part") != asset.size || Digest(dir/"payload.part") != asset.sha256)
                    throw std::runtime_error("暂存文件完整性验证失败");
                if (fs::exists(work)) throw std::runtime_error("更新暂存目录已存在");
                WriteAtomic(dir/"target",Platform::Target().u8string());
                WriteAtomic(dir/"pending",old);
                if (!fs::create_directory(work)) throw std::runtime_error("无法创建更新暂存目录");
                ownsWork = true;
                fs::permissions(work, fs::perms::owner_all, fs::perm_options::replace);
                Platform::Stage(dir/"payload.part",staged,asset.version);
                fs::remove(dir/"healthy");
                Platform::ArmRecovery(staged);
                if (!Config::ReadAutoAuthEnabled(GetConfigPath())) throw std::runtime_error("自动更新已暂停");
                WriteAtomic(dir/"ready","v"+asset.version);
                WaitForResident();
                restart = true;
                Platform::Install(staged,backup);
            }
            if (!recovering || !restart) {
                // Until the trial exits or confirms readiness neither a second
                // launch nor replacement of its executable is safe.
                restart = false;
                const auto healthy = [&] {
                    return fs::exists(dir/"healthy") && ReadSmall(dir/"healthy",64) == asset.version;
                };
                if (recovering) {
                    for (int i = 0; !healthy(); ++i) {
                        Runtime::SingleInstanceGuard probe(dir.parent_path()/"AutoSZUWeb.instance.lock");
                        if (probe.IsPrimary()) break;
                        if (i == 240) throw std::runtime_error("已有实例尚未确认，保留恢复记录");
                        std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    }
                }
                if (recovering && healthy()) {
                    // Power loss after confirmation but before cleanup.
                    Runtime::SingleInstanceGuard probe(dir.parent_path()/"AutoSZUWeb.instance.lock");
                    restart = probe.IsPrimary();
                } else if (Platform::Trial(healthy)) {
                    restart = false;
                    Log("升级成功 v"+asset.version);
                } else {
                    Platform::Restore(backup);
                    restart = true;
                    WriteAtomic(dir/"failed","v"+asset.version);
                    Log("新版启动失败，已回滚至 v"+old);
                }
                Cleanup(work);
            }
        } catch (const std::exception& e) {
            Log(e.what());
            if (!recovering && Platform::InstalledVersion() == old) {
                if (ownsWork) Cleanup(work);
                else if (!fs::exists(dir/"pending")) fs::remove(dir/"request");
            }
            if (!restart) return 1;
        }
    } catch (const std::exception& e) { Log(e.what()); return 1; }
    if (restart) Platform::StartResident();
    return 0;
}
}
