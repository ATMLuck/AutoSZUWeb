#include "update.h"
#include "update_manifest.h"
#include "build_version.h"
#include "file_path.h"
#include <windows.h>
#include <cstdlib>
#include <vector>
#include <memory>

namespace Update::Platform {
std::string Name() { return "Windows-x64"; }
fs::path Target() { return Directory().parent_path()/"AutoSZUWeb.exe"; }

static fs::path Self()
{
    std::wstring path(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    if (!n || n >= path.size()) throw std::runtime_error("无法读取进程路径");
    path.resize(n);
    return path;
}

static std::string VersionOf(const fs::path& exe)
{
    DWORD ignored = 0;
    DWORD length = GetFileVersionInfoSizeW(exe.c_str(), &ignored);
    if (!length) return "0.0.0"; // Legacy releases did not carry VERSIONINFO.
    std::vector<unsigned char> bytes(length);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT size = 0;
    if (!GetFileVersionInfoW(exe.c_str(),0,length,bytes.data()) ||
        !VerQueryValueW(bytes.data(),L"\\",reinterpret_cast<void**>(&info),&size) ||
        size < sizeof(*info) || info->dwSignature != VS_FFI_SIGNATURE)
        throw std::runtime_error("无法读取程序版本");
    return std::to_string(HIWORD(info->dwFileVersionMS))+"."+
           std::to_string(LOWORD(info->dwFileVersionMS))+"."+std::to_string(HIWORD(info->dwFileVersionLS));
}

std::string InstalledVersion() { return VersionOf(Target()); }

using Process = std::unique_ptr<void, decltype(&CloseHandle)>;
static Process Spawn(const fs::path& exe, const std::wstring& option)
{
    std::wstring cmd = L"\""+exe.wstring()+L"\" "+option;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi))
        throw std::system_error(GetLastError(),std::system_category(),"启动更新进程失败");
    CloseHandle(pi.hThread);
    return Process(pi.hProcess,CloseHandle);
}

void StartResident() { Spawn(Target(),L""); }

bool RouteStartup(bool explicitResident)
{
    auto installed = Target();
    if (fs::exists(installed) && fs::equivalent(Self(),installed)) return false;
    if (!fs::exists(installed) || ParseVersion(InstalledVersion()) < ParseVersion(Build::Version)) {
        auto source = installed;
        source += ".installing";
        fs::copy_file(Self(),source,fs::copy_options::overwrite_existing);
        if (!MoveFileExW(source.c_str(),installed.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
            auto error = GetLastError();
            fs::remove(source);
            throw std::system_error(error,std::system_category(),"请先退出旧版常驻实例后再升级");
        }
    }
    if (explicitResident) Spawn(installed, L"--resident-start");
    else StartResident();
    return true;
}

void StartHelper(bool recover)
{
    auto helper = Directory()/"helper.exe";
    if (!recover || !fs::exists(helper))
        fs::copy_file(Self(),helper,fs::copy_options::overwrite_existing);
    Spawn(helper,recover ? L"--recover-update" : L"--apply-update");
}

// A separate login entry can restore even a candidate that cannot start.
// The regular entry continues to point at the canonical executable.
static void RecoveryEntry(bool enable)
{
    if (const char* root = std::getenv("AUTOSZUWEB_DATA_ROOT"); root && *root) return;
    HKEY key = nullptr;
    LONG error = RegOpenKeyExW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",0,KEY_SET_VALUE,&key);
    if (error != ERROR_SUCCESS) throw std::system_error(error,std::system_category());
    if (enable) {
        const auto command = L"\""+(Directory()/"helper.exe").wstring()+L"\" --recover-update";
        error = RegSetValueExW(key,L"AutoSZUWebUpdate",0,REG_SZ,
            reinterpret_cast<const BYTE*>(command.c_str()),static_cast<DWORD>((command.size()+1)*sizeof(wchar_t)));
    } else {
        error = RegDeleteValueW(key,L"AutoSZUWebUpdate");
        if (error == ERROR_FILE_NOT_FOUND) error = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    if (error != ERROR_SUCCESS) throw std::system_error(error,std::system_category());
}
void ArmRecovery(const fs::path&) { RecoveryEntry(true); }
void DisarmRecovery() { RecoveryEntry(false); }

bool Trial(const std::function<bool()>& healthy)
{
    Process child(nullptr,CloseHandle);
    try { child = Spawn(Target(), L"--update-trial"); }
    catch (const std::system_error&) { return false; }
    for (int i = 0; i < 240; ++i) {
        if (WaitForSingleObject(child.get(),250) == WAIT_OBJECT_0) return false;
        if (healthy()) return true;
    }
    if (!TerminateProcess(child.get(),1) && WaitForSingleObject(child.get(),0) != WAIT_OBJECT_0)
        throw std::runtime_error("无法结束未确认的更新实例");
    if (WaitForSingleObject(child.get(),10000) != WAIT_OBJECT_0)
        throw std::runtime_error("等待未确认的更新实例退出超时");
    return false;
}

void Stage(const fs::path& payload,const fs::path& staged,const std::string& version)
{
    fs::copy_file(payload,staged);
    if (VersionOf(staged) != version) throw std::runtime_error("Windows 文件版本与清单不符");
    // Reserve the full backup before asking the running application to exit.
    const auto backup = staged.parent_path()/"previous";
    fs::copy_file(Target(),backup);
    const auto hash = Digest(Target());
    if (Digest(backup) != hash) throw std::runtime_error("备份文件校验失败");
    WriteAtomic(staged.parent_path()/"previous.sha256",hash);
}

void Install(const fs::path& staged,const fs::path&)
{
    for (int i = 0; i < 40; ++i) {
        if (MoveFileExW(staged.c_str(),Target().c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return;
        auto error = GetLastError();
        if ((error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED) || i == 39)
            throw std::system_error(error,std::system_category(),"替换 Windows 程序失败");
        Sleep(100);
    }
}
void Restore(const fs::path& backup)
{
    if (Digest(backup) != ReadSmall(backup.parent_path()/"previous.sha256",64))
        throw std::runtime_error("备份文件已损坏");
    Install(backup,{});
}
}
