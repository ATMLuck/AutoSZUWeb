#include <windows.h>
#include <cstdio>
#include <cwchar>

namespace
{
    int ReportError(DWORD error)
    {
        std::fprintf(stderr, "AutoSZUWeb: 无法运行主程序，Windows 错误码 %lu\n", error);
        return 1;
    }

    bool InheritStream(DWORD id, HANDLE& stream)
    {
        const HANDLE handle = GetStdHandle(id);
        if (!handle || handle == INVALID_HANDLE_VALUE) return true;
        stream = handle;
        return SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    }
}

int main(int argc, char**)
{
    wchar_t path[32768];
    const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return ReportError(GetLastError());
    // 入口只从安装目录的 bin 子目录启动，避免通过 PATH 再次找到自己。
    auto filename = std::wcsrchr(path, L'\\');
    if (!filename) return ReportError(ERROR_BAD_PATHNAME);
    *filename = L'\0';
    auto bin = std::wcsrchr(path, L'\\');
    if (!bin || _wcsicmp(bin, L"\\bin") != 0) return ReportError(ERROR_BAD_PATHNAME);
    if (wcscpy_s(bin, ARRAYSIZE(path) - (bin - path), L"\\AutoSZUWeb.exe"))
        return ReportError(ERROR_FILENAME_EXCED_RANGE);
    // 显式指定主程序路径，保留原始的 UTF-16 参数、引号和反斜杠。
    wchar_t command[32768];
    if (wcscpy_s(command, ARRAYSIZE(command), GetCommandLineW()))
        return ReportError(ERROR_FILENAME_EXCED_RANGE);
    const bool wait = argc > 1;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (wait)
    {
        startup.dwFlags = STARTF_USESTDHANDLES;
        if (!InheritStream(STD_INPUT_HANDLE, startup.hStdInput) ||
            !InheritStream(STD_OUTPUT_HANDLE, startup.hStdOutput) ||
            !InheritStream(STD_ERROR_HANDLE, startup.hStdError))
            return ReportError(GetLastError());
    }

    const UINT codePage = GetConsoleOutputCP();
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(path, command, nullptr, nullptr, wait, 0,
                        nullptr, nullptr, &startup, &child))
        return ReportError(GetLastError());
    CloseHandle(child.hThread);
    if (!wait)
    {
        CloseHandle(child.hProcess);
        return 0;
    }
    DWORD result = 1;
    const bool finished = WaitForSingleObject(child.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                          GetExitCodeProcess(child.hProcess, &result);
    const DWORD error = GetLastError();
    CloseHandle(child.hProcess);
    if (codePage && GetConsoleOutputCP() != codePage) SetConsoleOutputCP(codePage);
    return finished ? static_cast<int>(result) : ReportError(error);
}
