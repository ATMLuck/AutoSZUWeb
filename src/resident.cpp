#include "resident.h"
#include "config.h"
#include "file_path.h"
#include "single_instance.h"
#include "sys.h"
#include "update.h"

#include <algorithm>
#include <fstream>
#include <random>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <unistd.h>

extern char** environ;
#endif

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace
{
    fs::path Directory()
    {
        const auto data = GetDataDirectory();
        if (data.empty()) throw std::runtime_error("无法确定应用数据目录");
        return data / "resident";
    }

    std::string Token()
    {
        std::ifstream input(Directory() / "ready");
        std::string token;
        char buffer[33];
        input.read(buffer, sizeof(buffer));
        if (input.gcount() != 32) return {};
        token.assign(buffer, 32);
        if (token.find_first_not_of("0123456789abcdef") != token.npos) return {};
        return token;
    }

    template<class Predicate>
    bool WaitUntil(Predicate predicate, std::chrono::seconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        do
        {
            if (predicate()) return true;
            std::this_thread::sleep_for(100ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

#ifdef _WIN32
    void Launch()
    {
        const auto exe = CliExecutablePath();
        std::wstring command = L"\"" + exe.wstring() + L"\" --resident-start";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS,
                nullptr, nullptr, &startup, &child))
            throw std::system_error(GetLastError(), std::system_category());
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    }
#else
    enum class Startup { Normal, Explicit };

    void Launch(Startup startup = Startup::Explicit)
    {
        auto executable = CliExecutablePath().string();
        char option[] = "--resident-start";
        char* args[] = {executable.data(), startup == Startup::Explicit ? option : nullptr, nullptr};
        posix_spawnattr_t attributes;
        int error = posix_spawnattr_init(&attributes);
        if (error) throw std::system_error(error, std::generic_category());

        posix_spawn_file_actions_t actions;
        error = posix_spawn_file_actions_init(&actions);
        if (!error)
        {
            // 新会话与终端分离，关闭继承的管道，避免 shell 在父进程退出后继续等待 EOF。
            short flags = POSIX_SPAWN_SETSID;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
            flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
            error = posix_spawnattr_setflags(&attributes, flags);
            for (int fd = STDIN_FILENO; !error && fd <= STDERR_FILENO; ++fd)
                error = posix_spawn_file_actions_addopen(&actions, fd, "/dev/null", O_RDWR, 0);
            pid_t child;
            if (!error)
                error = posix_spawn(&child, executable.c_str(), &actions, &attributes, args, environ);
            posix_spawn_file_actions_destroy(&actions);
        }
        posix_spawnattr_destroy(&attributes);
        if (error) throw std::system_error(error, std::generic_category(), "无法启动后台进程");
    }
#endif
}

namespace Resident
{
    std::optional<bool> Running()
    {
        const auto path = GetDataDirectory();
        if (path.empty()) return {};
        const auto state = Runtime::ProbeInstance(path / "AutoSZUWeb.instance.lock");
        if (state == Runtime::LockState::Unknown) return {};
        return state == Runtime::LockState::Held;
    }

    bool Ready()
    {
        return Running().value_or(false) && !Token().empty();
    }

    void ClearStaleReadiness()
    {
        if (Running() == false) fs::remove(Directory() / "ready");
    }

#ifndef _WIN32
    bool LaunchFromTerminal(const char* invocation)
    {
        // shell 可用命令名或符号链接启动，即使三个标准流都被重定向。
        // Finder、LaunchAgent 和已脱离终端的子进程直接运行应用内的可执行文件。
        const auto path = fs::u8path(invocation);
        std::error_code error;
        const bool terminal = isatty(STDIN_FILENO) || isatty(STDOUT_FILENO) || isatty(STDERR_FILENO);
        const bool command = !path.has_parent_path() || fs::is_symlink(path, error);
        if (!terminal && !command) return false;
        if (!Running().value_or(false)) Launch(Startup::Normal);
        return true;
    }
#endif

    void Start()
    {
        const auto running = Running();
        if (!running) throw std::runtime_error("无法判断常驻实例状态");
        if (Ready()) return;
        const auto previous = Token();
        if (!*running)
        {
            auto path = GetConfigLocation();
#ifdef _WIN32
            if (!fs::exists(path) && fs::is_regular_file(GetUsersFolderPath() / "autoWEB.json"))
                path = GetUsersFolderPath() / "autoWEB.json";
#endif
            std::string account, password;
            Config::LoadCredentials(path, account, password);
            Launch();
        }
        if (!WaitUntil([&] { return Ready() && (*running || Token() != previous); }, 20s))
            throw std::runtime_error("未确认常驻实例就绪，请检查日志");
    }

    void Stop()
    {
        const auto running = Running();
        if (!running) throw std::runtime_error("无法判断常驻实例状态");
        if (!*running) return;
#ifdef _WIN32
        if (fs::exists(Update::Directory() / "request") || fs::exists(Update::Directory() / "pending"))
            throw std::runtime_error("正在交接更新，请稍后重试");
#endif
        const auto token = Token();
        if (token.empty()) throw std::runtime_error("实例正在初始化或为旧版，请稍后重试或手动退出");
        Config::WriteAtomic(Directory() / ("stop-" + token), "");
        if (!WaitUntil([] { return Running() == false; }, 40s))
            throw std::runtime_error("等待常驻实例退出超时");
    }

    Control::Control() : directory_(Directory())
    {
#ifdef _WIN32
        fs::create_directories(directory_);
#else
        if (mkdir(directory_.c_str(), 0700) != 0 && errno != EEXIST)
            throw std::system_error(errno, std::generic_category());
        struct stat entry{};
        if (lstat(directory_.c_str(), &entry) != 0 || !S_ISDIR(entry.st_mode) ||
            entry.st_uid != getuid() || (entry.st_mode & 077))
            throw std::runtime_error("常驻控制目录权限不正确");
#endif
        for (const auto& entry : fs::directory_iterator(directory_))
            if (entry.path().filename().u8string().rfind("stop-", 0) == 0)
                fs::remove(entry);
        std::random_device random;
        for (int i = 0; i < 32; ++i) token_ += "0123456789abcdef"[random() % 16];
        Config::WriteAtomic(directory_ / "ready", token_);
    }

    Control::~Control()
    {
        std::error_code ignored;
        fs::remove(directory_ / "ready", ignored);
        fs::remove(directory_ / ("stop-" + token_), ignored);
    }

    bool Control::ShouldStop() const
    {
        std::error_code ignored;
        return fs::exists(directory_ / ("stop-" + token_), ignored);
    }

    void Control::Wait(std::chrono::milliseconds interval) const
    {
        const auto until = std::chrono::steady_clock::now() + interval;
        while (!ShouldStop() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(100ms);
    }
}
