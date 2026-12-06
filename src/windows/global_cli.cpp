#include "../global_cli.h"
#include "file_path.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <windows.h>
#include <cstdlib>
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
}

GlobalCli::Json GlobalCli::PlatformEntry(std::optional<bool> enabled, Json& state,
                                         const std::function<void()>& save)
{
    const auto directory = GetDataDirectory();
    const auto target = directory / "AutoSZUWeb.exe";
    auto owned = state.value("path_entry", std::string{});
    if (enabled && *enabled && !fs::is_regular_file(target))
        throw std::runtime_error("请先完成正常安装再登记终端入口");
    UserEnvironment environment;
    environment.Open(enabled && (*enabled || !owned.empty()));
    const auto registered = [&] {
        for (const auto& entry : Entries(environment.value))
            if (Same(Expanded(entry), directory)) return true;
        return false;
    };
    if (enabled && *enabled && !registered())
    {
        const auto entry = directory.wstring();
        if (entry.find(L';') != entry.npos) throw std::runtime_error("安装路径包含分号");
        state["path_entry"] = directory.u8string();
        state["path_previously_missing"] = !environment.exists;
        save();
        if (!environment.value.empty()) environment.value += L';';
        environment.value += entry;
        environment.Write();
    }
    else if (enabled && !*enabled && !owned.empty())
    {
        auto entries = Entries(environment.value);
        const auto entry = fs::u8path(owned).wstring();
        const auto count = std::count(entries.begin(), entries.end(), entry);
        if (count == 1)
        {
            entries.erase(std::find(entries.begin(), entries.end(), entry));
            environment.value.clear();
            for (size_t i = 0; i < entries.size(); ++i)
            {
                if (i) environment.value += L';';
                environment.value += entries[i];
            }
            environment.Write(entries.empty() && state.value("path_previously_missing", false));
        }
        state.erase("path_entry");
        state.erase("path_previously_missing");
        save();
    }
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
    return {{"target", target.u8string()}, {"registered", registered()},
            {"visible", Same(resolved, target)}, {"resolved", resolved.u8string()},
            {"hint", resolved.empty() ? "请从已刷新用户环境的父进程重新打开终端" :
                Same(resolved, target) ? "" : "PATH 中的同名程序优先，请检查命令解析顺序"}};
}
