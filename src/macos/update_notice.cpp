#include "update.h"

#include <cerrno>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/wait.h>
#include <system_error>
#include <vector>

extern char** environ;

void Update::ShowUpdateNotice(const std::string& tag)
{
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> executable(size);
    if (_NSGetExecutablePath(executable.data(), &size) != 0)
        throw std::runtime_error("无法获取当前应用路径");

    // AppKit runs on the notification process's main thread. The resident
    // process continues monitoring the connection while the panel is open.
    char option[] = "--show-update";
    std::string version = tag;
    char* args[] = {executable.data(), option, version.data(), nullptr};
    pid_t child;
    const int error = posix_spawn(&child, args[0], nullptr, nullptr, args, environ);
    if (error != 0)
        throw std::system_error(error, std::generic_category(), "无法启动更新提醒");

    int status = 0;
    pid_t waited;
    do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    if (waited < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error("更新提醒进程未正常退出");
}
