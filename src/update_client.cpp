#include "update.h"
#include "update_manifest.h"
#include "build_version.h"
#include "config.h"
#include "file_path.h"
#include "single_instance.h"
#include "update_http.h"
#include <nlohmann/json.hpp>
#include <chrono>
#include <fstream>
#include <sstream>
#include <thread>

namespace Update {
namespace {
constexpr char Api[] = "https://api.github.com/repos/ATMLuck/AutoSZUWeb/releases/latest";
constexpr char Downloads[] = "https://github.com/ATMLuck/AutoSZUWeb/releases/download/";

std::string FetchText(const std::string& url, size_t limit)
{
    std::ostringstream out;
    Fetch(url, out, limit);
    return out.str();
}

struct Release {
    nlohmann::json data;
    std::string tag;
    std::string url(const std::string& name) const {
        const auto expected = std::string(Downloads)+tag+"/"+name;
        for (const auto& entry : data.at("assets")) {
            if (entry.at("name") == name && entry.at("browser_download_url") == expected)
                return expected;
        }
        throw std::runtime_error("Release 缺少资产 "+name);
    }
};
Release Latest()
{
    auto data = nlohmann::json::parse(FetchText(Api, 1024*1024));
    if (data.at("draft") != false || data.at("prerelease") != false)
        throw std::runtime_error("非正式 Release");
    auto tag = data.at("tag_name").get<std::string>();
    ParseVersion(tag);
    return {std::move(data), tag};
}
}

std::string Check()
{
    auto release = Latest();
    return std::string("本机 v")+Build::Version+"，GitHub "+release.tag+
        (ParseVersion(release.tag) > ParseVersion(Build::Version) ? "（有新版本）" : "（已是最新或更高版本）");
}

Attempt DownloadAndHandoff()
{
    try {
        const auto dir = Directory();
        std::string tag;
        {
            Runtime::SingleInstanceGuard lock(MaintenanceLock());
            auto config = dir.parent_path()/"setting.json";
            if (!lock.IsPrimary() || !fs::is_regular_file(config) || !Config::ReadAutoAuthEnabled(config))
                return Attempt::Retry;
            const auto release = Latest();
            tag = release.tag;
            if (ParseVersion(tag) <= ParseVersion(Build::Version)) return Attempt::Current;
            fs::create_directories(dir);
            if (fs::exists(dir/"failed") && ReadSmall(dir/"failed", 64) == tag) return Attempt::Current;
            if (fs::exists(dir/"pending")) throw std::runtime_error("已有待恢复的更新");
            auto manifest = FetchText(release.url("update-manifest.json"), 32768);
            auto signature = FetchText(release.url("update-manifest.sig"), 64);
            auto asset = VerifyManifest(manifest, signature, Build::UpdateKey, tag, Platform::Name());
            std::ofstream out(dir/"payload.part", std::ios::binary|std::ios::trunc);
            if (!out) throw std::runtime_error("无法创建下载文件");
            Fetch(release.url(asset.name), out, asset.size);
            out.close();
            if (!out || fs::file_size(dir/"payload.part") != asset.size || Digest(dir/"payload.part") != asset.sha256)
                throw std::runtime_error("更新包校验失败");
            if (!fs::is_regular_file(config) || !Config::ReadAutoAuthEnabled(config)) return Attempt::Retry;
            WriteAtomic(dir/"manifest", manifest);
            WriteAtomic(dir/"signature", signature);
            WriteAtomic(dir/"request", tag);
            fs::remove(dir/"ready");
            Platform::StartHelper(false);
        }
        // The helper owns the maintenance lock and preflights the install before asking us to exit.
        for (int i = 0; i < 1200; ++i) {
            if (fs::exists(dir/"ready") && ReadSmall(dir/"ready",64) == tag) return Attempt::Restart;
            if (!fs::exists(dir/"request")) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    } catch (const std::exception& e) { Log(e.what()); }
    return Attempt::Retry;
}
}
