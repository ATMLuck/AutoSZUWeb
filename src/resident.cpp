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
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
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

    void Launch()
    {
        const auto exe = CliExecutablePath();
#ifdef _WIN32
        std::wstring command = L"\"" + exe.wstring() + L"\" --resident-start";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS,
                nullptr, nullptr, &startup, &child))
            throw std::system_error(GetLastError(), std::system_category());
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
#else
        const auto child = fork();
        if (child < 0) throw std::system_error(errno, std::generic_category());
        if (child == 0)
        {
            if (setsid() < 0) _exit(1);
            const auto worker = fork();
            if (worker < 0) _exit(1);
            if (worker > 0) _exit(0);
            const int stream = open("/dev/null", O_RDWR);
            if (stream < 0) _exit(1);
            for (int fd = 0; fd < 3; ++fd)
                if (dup2(stream, fd) < 0) _exit(1);
            if (stream > 2) close(stream);
            execl(exe.c_str(), exe.c_str(), "--resident-start", static_cast<char*>(nullptr));
            _exit(1);
        }
        int status = 0;
        pid_t waited;
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
        if (waited != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
            throw std::runtime_error("无法启动后台进程");
#endif
    }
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
