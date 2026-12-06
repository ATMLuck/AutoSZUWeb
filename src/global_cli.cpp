#include "global_cli.h"
#include "config.h"
#include "file_path.h"
#include "single_instance.h"

#include <nlohmann/json.hpp>
#include <cstdlib>
#include <stdexcept>

namespace fs = std::filesystem;

namespace GlobalCli
{
    namespace
    {
        fs::path StatePath()
        {
            const auto directory = GetDataDirectory();
            if (directory.empty()) throw std::runtime_error("无法确定应用数据目录");
            return directory / "global-cli.json";
        }

        Json ReadState(const fs::path& path)
        {
            return fs::exists(path) ? Config::Read(path) : Json::object();
        }

        bool IsIsolated()
        {
            const char* root = std::getenv("AUTOSZUWEB_DATA_ROOT");
            const char* environment = std::getenv("AUTOSZUWEB_CLI_TEST_ENVIRONMENT");
            return root && *root && !(environment && *environment);
        }
    }

    Json Status()
    {
        auto state = ReadState(StatePath());
        auto report = IsIsolated() ? Json{{"registered", false}, {"visible", false}} :
            PlatformEntry(std::nullopt, state, [] {});
        report["enabled"] = state.value("GlobalCliEnabled", true);
        return report;
    }

    Json SetEnabled(std::optional<bool> enabled)
    {
        if (!enabled && IsIsolated()) return {{"isolated", true}};
        const auto path = StatePath();
        fs::create_directories(path.parent_path());
        Runtime::SingleInstanceGuard lock(path.parent_path() / "global-cli.lock");
        if (!lock.IsPrimary()) throw std::runtime_error("终端入口正在修改，请重试");
        auto state = ReadState(path);
        const auto save = [&] { Config::WriteAtomic(path, state.dump(2)); };
        if (enabled && state.value("GlobalCliEnabled", true) != *enabled)
        {
            state["GlobalCliEnabled"] = *enabled;
            save();
        }
        const bool desired = state.value("GlobalCliEnabled", true);
        auto report = IsIsolated() ? Json{{"registered", false}, {"visible", false}} :
            PlatformEntry(desired, state, save);
        report["enabled"] = desired;
        return report;
    }

    void Remove()
    {
        if (fs::exists(StatePath())) SetEnabled(false);
    }
}
