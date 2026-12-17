#include "../global_cli.h"
#include "config.h"
#include "file_path.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <windows.h>
#include <cstdlib>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    struct UserEnvironment
    {
        HKEY key = nullptr;
        DWORD type = REG_EXPAND_SZ;
        std::wstring value;
        bool exists = false;
        ~UserEnvironment() { if (key) RegCloseKey(key); }

        void Open(bool write)
        {
            const char* test = std::getenv("AUTOSZUWEB_CLI_TEST_ENVIRONMENT");
            const auto location = test && *test ? fs::u8path(test).wstring() : L"Environment";
            const auto error = write ?
                RegCreateKeyExW(HKEY_CURRENT_USER, location.c_str(), 0, nullptr, 0,
                    KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr) :
                RegOpenKeyExW(HKEY_CURRENT_USER, location.c_str(), 0, KEY_QUERY_VALUE, &key);
            if (error == ERROR_FILE_NOT_FOUND && !write) return;
            if (error != ERROR_SUCCESS) throw std::system_error(error, std::system_category());
            DWORD size = 0;
            const auto query = RegQueryValueExW(key, L"Path", nullptr, &type, nullptr, &size);
            if (query == ERROR_FILE_NOT_FOUND) { type = REG_EXPAND_SZ; return; }
            if (query != ERROR_SUCCESS) throw std::system_error(query, std::system_category());
            if (type != REG_SZ && type != REG_EXPAND_SZ) throw std::runtime_error("用户 Path 类型错误");
            std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1);
            const auto read = RegQueryValueExW(key, L"Path", nullptr, &type,
                reinterpret_cast<BYTE*>(buffer.data()), &size);
            if (read != ERROR_SUCCESS) throw std::system_error(read, std::system_category());
            value = buffer.data();
            exists = true;
        }

        void Write(bool removeValue = false)
        {
            const auto result = removeValue ? RegDeleteValueW(key, L"Path") :
                RegSetValueExW(key, L"Path", 0, type, reinterpret_cast<const BYTE*>(value.c_str()),
                    static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
            if (result != ERROR_SUCCESS) throw std::system_error(result, std::system_category());
            if (!std::getenv("AUTOSZUWEB_CLI_TEST_ENVIRONMENT"))
                SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                    reinterpret_cast<LPARAM>(L"Environment"), SMTO_ABORTIFHUNG, 1000, nullptr);
        }
    };

    std::vector<std::wstring> Entries(const std::wstring& value)
    {
        std::vector<std::wstring> entries;
        if (value.empty()) return entries;
        size_t start = 0;
        for (;;)
        {
            const auto end = value.find(L';', start);
            entries.push_back(value.substr(start, end == value.npos ? end : end - start));
            if (end == value.npos) return entries;
            start = end + 1;
        }
    }

    fs::path Expanded(std::wstring value)
    {
        if (value.size() > 1 && value.front() == L'"' && value.back() == L'"')
            value = value.substr(1, value.size() - 2);
        const DWORD size = ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
        std::wstring result(size, L'\0');
        if (size && ExpandEnvironmentStringsW(value.c_str(), result.data(), size) == size)
        {
            result.pop_back();
            value = result;
        }
        fs::path path = fs::path(value).lexically_normal();
        if (path.has_relative_path() && path.filename().empty()) path = path.parent_path();
        path.make_preferred();
        return path;
    }

    bool Same(const fs::path& a, const fs::path& b)
    {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
    }

    void InstallLauncher(const fs::path& target)
    {
        const auto resource = FindResourceW(nullptr, L"CLI_LAUNCHER", MAKEINTRESOURCEW(10));
        if (!resource) throw std::runtime_error("缺少内嵌终端启动器");
        const auto size = SizeofResource(nullptr, resource);
        const auto data = static_cast<const char*>(LockResource(LoadResource(nullptr, resource)));
        if (!size || !data) throw std::runtime_error("无法读取内嵌终端启动器");

        // 运行中的启动器可能正等待本次命令结束，内容相同时无需替换。
        if (fs::is_regular_file(target) && fs::file_size(target) == size)
        {
            std::string current(size, '\0');
            std::ifstream input(target, std::ios::binary);
            if (input.read(current.data(), size) && std::equal(current.begin(), current.end(), data))
                return;
        }
        fs::create_directories(target.parent_path());
        Config::WriteAtomic(target, std::string(data, size));
    }

    void UpdatePath(UserEnvironment& environment, const fs::path& directory, bool enable,
                    GlobalCli::Json& state, const std::function<void()>& save)
    {
        const auto legacy = directory.parent_path();
        const auto owned = state.value("path_entry", std::string{});
        auto entries = Entries(environment.value);
        const auto registered = std::any_of(entries.begin(), entries.end(),
            [&](const auto& entry) { return Same(Expanded(entry), directory); });
        if (enable && !registered)
        {
            if (directory.wstring().find(L';') != std::wstring::npos)
                throw std::runtime_error("安装路径包含分号");
            // 先记下两项的归属，注册表写入中断后可重试迁移或关闭入口。
            if (owned == legacy.u8string()) state["migrating_path"] = true;
            if (owned.empty() || !environment.exists) state["path_previously_missing"] = !environment.exists;
            state["path_entry"] = directory.u8string();
            save();
            const auto before = std::find_if(entries.begin(), entries.end(),
                [&](const auto& entry) { return Same(Expanded(entry), legacy); });
            entries.insert(before, directory.wstring());
        }
        const auto eraseOwned = [&](const fs::path& path) {
            const auto& entry = path.native();
            if (std::count(entries.begin(), entries.end(), entry) == 1)
                entries.erase(std::find(entries.begin(), entries.end(), entry));
        };
        if (owned == legacy.u8string() || state.value("migrating_path", false)) eraseOwned(legacy);
        if (!enable && owned == directory.u8string()) eraseOwned(directory);

        std::wstring value;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            if (i) value += L';';
            value += entries[i];
        }
        if (value != environment.value)
        {
            environment.value = value;
            environment.Write(entries.empty() && state.value("path_previously_missing", false));
        }
        const bool migrated = state.erase("migrating_path") != 0;
        if ((!enable || (registered && owned == legacy.u8string())) && !owned.empty())
        {
            state.erase("path_entry");
            state.erase("path_previously_missing");
            save();
        }
        else if (migrated) save();
    }
}

GlobalCli::Json GlobalCli::PlatformEntry(std::optional<bool> enabled, Json& state,
                                         const std::function<void()>& save)
{
    const auto root = GetDataDirectory();
    const auto directory = root / "bin";
    const auto target = directory / "AutoSZUWeb.exe";
    if (enabled.value_or(false))
    {
        if (!fs::is_regular_file(root / "AutoSZUWeb.exe"))
            throw std::runtime_error("请先完成正常安装再登记终端入口");
        InstallLauncher(target);
    }
    UserEnvironment environment;
    const bool edit = enabled && (*enabled || state.contains("path_entry"));
    environment.Open(edit);
    if (edit) UpdatePath(environment, directory, *enabled, state, save);
    const auto entries = Entries(environment.value);
    const bool registered = std::any_of(entries.begin(), entries.end(),
        [&](const auto& entry) { return Same(Expanded(entry), directory); });
    const DWORD size = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    std::wstring current(size, L'\0');
    if (size)
    {
        const DWORD read = GetEnvironmentVariableW(L"PATH", current.data(), size);
        current.resize(read < size ? read : 0);
    }
    fs::path resolved;
    for (const auto& entry : Entries(current))
    {
        const auto folder = Expanded(entry);
        if (!folder.is_absolute()) continue;
        const auto candidate = folder / "AutoSZUWeb.exe";
        std::error_code ignored;
        if (fs::is_regular_file(candidate, ignored)) { resolved = candidate; break; }
    }
    return {{"target", target.u8string()}, {"registered", registered},
            {"visible", Same(resolved, target)}, {"resolved", resolved.u8string()},
            {"hint", registered && !fs::is_regular_file(target) ? "启动器缺失，请重新启用终端入口" :
                resolved.empty() || Same(resolved, root / "AutoSZUWeb.exe") ? "请从已刷新用户环境的父进程重新打开终端" :
                Same(resolved, target) ? "" : "PATH 中的同名程序优先，请检查命令解析顺序"}};
}
