#include "sys.h"
#include "file_path.h"
#include <cstdlib>

#include "app_ui.h"
#include "internal/credential_crypto.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include <windows.h>
#include <shellapi.h>
#include <dpapi.h>
#include <wincrypt.h>

namespace fs = std::filesystem;

void SetAutoStart()
{
    // An isolated data root is used by integration tests and portable test runs.
    if (const char* root = std::getenv("AUTOSZUWEB_DATA_ROOT"); root && *root)
        return;
    const auto installed = GetConfigPath().parent_path() / "AutoSZUWeb.exe";
    const std::wstring destinationPath = L"\"" + installed.wstring() + L"\"";

    HKEY key = nullptr;
    const LONG openResult = RegOpenKeyExW(HKEY_CURRENT_USER,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run",
        0, KEY_SET_VALUE, &key);
    if (openResult != ERROR_SUCCESS)
    {
        AppUI::ShowMessage("打开注册表失败");
        return;
    }
    const LONG writeResult = RegSetValueExW(key, L"AutoSZUWeb", 0, REG_SZ,
        reinterpret_cast<const BYTE*>(destinationPath.c_str()),
        static_cast<DWORD>((destinationPath.size() + 1) * sizeof(WCHAR)));
    RegCloseKey(key);
    if (writeResult != ERROR_SUCCESS)
        AppUI::ShowMessage("写入注册表失败");
}

std::vector<std::string> GetUtf8Arguments(int, char**)
{
    int wideCount = 0;
    LPWSTR* wideArguments = CommandLineToArgvW(GetCommandLineW(), &wideCount);
    if (!wideArguments)
        return {};

    std::vector<std::string> arguments;
    arguments.reserve(static_cast<size_t>(wideCount > 1 ? wideCount - 1 : 0));
    for (int i = 1; i < wideCount; ++i)
    {
        const int length = WideCharToMultiByte(CP_UTF8, 0,
            wideArguments[i], lstrlenW(wideArguments[i]), nullptr, 0, nullptr, nullptr);
        if (length <= 0)
        {
            arguments.emplace_back();
            continue;
        }
        std::string converted(static_cast<size_t>(length), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wideArguments[i], lstrlenW(wideArguments[i]),
            converted.data(), length, nullptr, nullptr);
        arguments.push_back(std::move(converted));
    }
    LocalFree(wideArguments);
    return arguments;
}

bool PrepareCliConsole()
{
    static const bool available = [] {
        const auto valid = [](HANDLE handle) {
            return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
        };
        const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
        const HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
        DWORD mode;
        const bool attach = GetConsoleMode(input, &mode) || AttachConsole(ATTACH_PARENT_PROCESS);
        const auto restore = [&](DWORD id, HANDLE handle, FILE* stream, const char* name, const char* access) {
            if (valid(handle)) SetStdHandle(id, handle);
            else if (attach) freopen(name, access, stream);
        };
        restore(STD_INPUT_HANDLE, input, stdin, "CONIN$", "r");
        restore(STD_OUTPUT_HANDLE, output, stdout, "CONOUT$", "w");
        restore(STD_ERROR_HANDLE, error, stderr, "CONOUT$", "w");
        if (attach) SetConsoleOutputCP(CP_UTF8);
        return valid(output) || valid(error) || attach;
    }();
    return available;
}

bool CliInputIsTerminal()
{
    DWORD mode;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode);
}

void DisableCliSystemPrompts() {}

std::string ReadCliPassword()
{
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    if (!GetConsoleMode(input, &mode) ||
        !SetConsoleMode(input, (mode | ENABLE_LINE_INPUT) & ~(ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT)))
        throw std::runtime_error("无法设置终端隐藏输入");
    struct Restore { HANDLE input; DWORD mode; ~Restore() { SetConsoleMode(input, mode); } };
    const Restore restore{input, mode};
    std::wstring password;
    for (;;)
    {
        wchar_t buffer[256];
        DWORD count = 0;
        if (!ReadConsoleW(input, buffer, 256, &count, nullptr) || !count)
            throw std::runtime_error("无法读取密码");
        password.append(buffer, count);
        if (password.find(L'\3') != std::wstring::npos || password.size() > 4096)
            throw std::runtime_error("密码输入已中止或过长");
        // 禁用 ENABLE_PROCESSED_INPUT 后，按回车可能只返回 CR。
        if (password.back() == L'\r' || password.back() == L'\n') break;
    }
    password.pop_back();
    if (!password.empty() && password.back() == L'\r') password.pop_back();
    return fs::path(password).u8string();
}

fs::path CliExecutablePath()
{
    std::wstring path(32768, L'\0');
    const DWORD count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!count || count >= path.size()) throw std::runtime_error("无法读取程序路径");
    path.resize(count);
    return path;
}

bool IsAutoStartRegistered()
{
    if (const char* root = std::getenv("AUTOSZUWEB_DATA_ROOT"); root && *root) return false;
    std::wstring value(32768, L'\0');
    DWORD size = static_cast<DWORD>(value.size() * sizeof(wchar_t));
    const auto result = RegGetValueW(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"AutoSZUWeb", RRF_RT_REG_SZ, nullptr, value.data(), &size);
    if (result == ERROR_FILE_NOT_FOUND) return false;
    if (result != ERROR_SUCCESS) throw std::system_error(result, std::system_category());
    const auto expected = L"\"" + (GetDataDirectory() / "AutoSZUWeb.exe").wstring() + L"\"";
    return CompareStringOrdinal(value.c_str(), -1, expected.c_str(), -1, TRUE) == CSTR_EQUAL;
}

void ApplyAutoStart(bool enabled)
{
    if (const char* root = std::getenv("AUTOSZUWEB_DATA_ROOT"); root && *root) return;
    const auto executable = GetDataDirectory() / "AutoSZUWeb.exe";
    if (enabled && !fs::is_regular_file(executable)) throw std::runtime_error("请先完成正常安装");
    HKEY key = nullptr;
    LONG error = RegOpenKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run",
        0, KEY_SET_VALUE, &key);
    if (error == ERROR_FILE_NOT_FOUND && !enabled) return;
    if (error != ERROR_SUCCESS) throw std::system_error(error, std::system_category());
    if (enabled)
    {
        const auto value = L"\"" + executable.wstring() + L"\"";
        error = RegSetValueExW(key, L"AutoSZUWeb", 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    }
    else error = RegDeleteValueW(key, L"AutoSZUWeb");
    RegCloseKey(key);
    if (error != ERROR_SUCCESS && (enabled || error != ERROR_FILE_NOT_FOUND))
        throw std::system_error(error, std::system_category());
}

void RemoveAutoStart()
{
    if (const char* root = std::getenv("AUTOSZUWEB_DATA_ROOT"); root && *root) return;
    HKEY key = nullptr;
    const LONG openResult = RegOpenKeyExW(HKEY_CURRENT_USER,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run",
        0, KEY_SET_VALUE, &key);
    if (openResult != ERROR_SUCCESS)
        return;
    // 值不存在（ERROR_FILE_NOT_FOUND）视为成功：本来就没有自启动。
    RegDeleteValueW(key, L"AutoSZUWeb");
    RegCloseKey(key);
}

bool RemoveCredentialKey(std::string&)
{
    // DPAPI 密文保存在配置文件内，无独立密钥可删。
    return true;
}

namespace
{
    // 运行中的 exe 无法直接删除；派生独立 cmd 进程在本进程退出后延迟删除，
    // 派生失败时回退为重启后删除。ping 用于等待（timeout 依赖控制台输入）。
    bool ScheduleDelayedDeletion(const std::vector<fs::path>& files,
                                 const std::vector<fs::path>& directories)
    {
        std::wstring command = L"cmd.exe /d /v:off /c ping -n 3 127.0.0.1 >nul";
        for (const auto& file : files)
            command += L" & del /f /q \"" + file.wstring() + L"\"";
        // 只移除空目录，保留卸载后新建的文件。
        for (const auto& directory : directories)
            command += L" & rd \"" + directory.wstring() + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        {
            CloseHandle(process.hProcess);
            CloseHandle(process.hThread);
            return true;
        }
        for (const auto& file : files)
            if (!MoveFileExW(file.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) return false;
        for (const auto& directory : directories)
            if (!MoveFileExW(directory.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) return false;
        return true;
    }
}

bool RemovePlatformResidue(std::vector<fs::path>& leftovers, std::string& error)
{
    const auto root = GetUsersFolderPath();
    const auto running = CliExecutablePath();
    std::vector<fs::path> files{running};
    std::vector<fs::path> directories;
    if (!root.empty())
    {
        std::error_code ignored;
        fs::remove(root / "autoWEB.json", ignored);
        const auto installation = root / "AutoSZUWeb";
        const auto bin = installation / "bin";
        // CLI 卸载期间，主程序和正在等待退出码的启动器都可能占用文件。
        for (const auto& file : {installation / "AutoSZUWeb.exe", bin / "AutoSZUWeb.exe"})
            if (file != running && fs::is_regular_file(file, ignored)) files.push_back(file);
        for (const auto& directory : {bin, installation})
        {
            if (!fs::is_directory(directory, ignored)) continue;
            bool managed = true;
            for (const auto& entry : fs::directory_iterator(directory))
            {
                if (std::find(files.begin(), files.end(), entry.path()) == files.end() &&
                    std::find(directories.begin(), directories.end(), entry.path()) == directories.end())
                    managed = false;
            }
            if (managed) directories.push_back(directory);
        }
    }
    if (!ScheduleDelayedDeletion(files, directories))
    {
        error = "无法安排程序退出后删除，请关闭程序并手动清理安装目录";
        return false;
    }
    for (const auto& file : files)
        leftovers.erase(std::remove(leftovers.begin(), leftovers.end(), file), leftovers.end());
    for (const auto& directory : directories)
        leftovers.erase(std::remove(leftovers.begin(), leftovers.end(), directory), leftovers.end());
    return true;
}

std::string EncryptStr(const std::string& plaintext)
{
    DATA_BLOB input{};
    input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plaintext.data()));
    input.cbData = static_cast<DWORD>(plaintext.size());
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"AutoSZUWeb", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
    {
        CredentialCrypto::SetError("Windows DPAPI 加密失败，错误码=" + std::to_string(GetLastError()));
        return {};
    }
    std::string encoded = CredentialCrypto::Base64Encode(output.pbData, output.cbData);
    LocalFree(output.pbData);
    CredentialCrypto::ClearError();
    return encoded;
}

std::string DecryptStr(const std::string& ciphertext)
{
    std::vector<unsigned char> decoded = CredentialCrypto::Base64Decode(ciphertext);
    if (decoded.empty())
    {
        CredentialCrypto::SetError("Windows DPAPI 密文 Base64 格式无效");
        return {};
    }
    DATA_BLOB input{};
    input.pbData = decoded.data();
    input.cbData = static_cast<DWORD>(decoded.size());
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
    {
        CredentialCrypto::SetError("Windows DPAPI 解密失败，错误码=" + std::to_string(GetLastError()));
        return {};
    }
    std::string plaintext(reinterpret_cast<char*>(output.pbData), output.cbData);
    LocalFree(output.pbData);
    CredentialCrypto::ClearError();
    return plaintext;
}
