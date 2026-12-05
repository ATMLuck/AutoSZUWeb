#include "update.h"
#include "update_signature.h"
#import <Foundation/Foundation.h>
#include <mach-o/dyld.h>
#include <mach/machine.h>
#include <spawn.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <vector>

extern char** environ;

namespace Update::Platform {
std::string Name()
{
#if defined(__arm64__) || defined(__aarch64__)
    return "macOS-arm64";
#else
    return "macOS-x86_64";
#endif
}

fs::path Target()
{
    static const fs::path bundle = [] {
        uint32_t n = 0;
        _NSGetExecutablePath(nullptr,&n);
        std::vector<char> buf(n);
        if (_NSGetExecutablePath(buf.data(),&n)) throw std::runtime_error("无法获取应用路径");
        const auto exe = fs::canonical(buf.data());
        auto app = exe.parent_path().parent_path().parent_path();
        if (app.extension() != ".app" || exe != app/"Contents/MacOS/AutoSZUWeb")
            throw std::runtime_error("自动更新需要完整的 .app");
        if (app.filename() == "candidate.app" &&
            app.parent_path().filename().string().rfind(".AutoSZUWeb-update-",0) == 0) {
            const fs::path name = ReadSmall(app.parent_path()/"bundle-name",1024);
            if (name != name.filename() || name.extension() != ".app")
                throw std::runtime_error("无法确认恢复目标");
            return app.parent_path().parent_path()/name;
        }
        return app;
    }();
    return bundle;
}
bool RouteStartup() { return false; }

static std::string Metadata(const fs::path& app, NSString* key)
{
    @autoreleasepool {
        NSDictionary* plist = [NSDictionary dictionaryWithContentsOfFile:
            [NSString stringWithUTF8String:(app/"Contents/Info.plist").c_str()]];
        id value = [plist objectForKey:key];
        if (![value isKindOfClass:[NSString class]]) throw std::runtime_error("无效 Info.plist");
        return std::string([value UTF8String]);
    }
}
std::string InstalledVersion() { return Metadata(Target(),@"CFBundleShortVersionString"); }

static pid_t Spawn(std::vector<std::string> args)
{
    std::vector<char*> argv;
    for (auto& s : args) argv.push_back(s.data());
    argv.push_back(nullptr);
    pid_t child;
    posix_spawnattr_t attr;
    int e = posix_spawnattr_init(&attr);
    if (e) throw std::system_error(e,std::generic_category());
    e = posix_spawnattr_setflags(&attr,POSIX_SPAWN_SETPGROUP);
    if (!e) e = posix_spawnattr_setpgroup(&attr,0);
    if (!e) e = posix_spawn(&child,argv.front(),nullptr,&attr,argv.data(),environ);
    posix_spawnattr_destroy(&attr);
    if (e) throw std::system_error(e,std::generic_category(),"无法启动 "+args.front());
    return child;
}

void RunUpdateTool(std::vector<std::string> args)
{
    pid_t child = Spawn(args);
    int status = 0;
    pid_t waited;
    do { waited = waitpid(child,&status,0); } while (waited < 0 && errno == EINTR);
    if (waited < 0 || !WIFEXITED(status) || WEXITSTATUS(status))
        throw std::runtime_error(args.front()+" 失败");
}
static std::string Exe() { return (Target()/"Contents/MacOS/AutoSZUWeb").string(); }
void StartHelper(bool recover) { Spawn({Exe(),recover ? "--recover-update" : "--apply-update"}); }
void StartResident() { Spawn({Exe()}); }

static fs::path RecoveryAgent()
{
    const char* dir = std::getenv("AUTOSZUWEB_LAUNCH_AGENT_DIR");
    fs::path agents = dir && *dir ? fs::path(dir) :
        fs::path([NSHomeDirectory() fileSystemRepresentation])/"Library/LaunchAgents";
    return agents/"com.autoszuweb.AutoSZUWeb.recovery.plist";
}

void ArmRecovery(const fs::path& staged)
{
    // After the atomic swap this path contains the previously running signed app.
    WriteAtomic(staged.parent_path()/"bundle-name",Target().filename().string());
    @autoreleasepool {
        auto agent = RecoveryAgent();
        fs::create_directories(agent.parent_path());
        NSString* executable = [NSString stringWithUTF8String:(staged/"Contents/MacOS/AutoSZUWeb").c_str()];
        NSDictionary* plist = @{@"Label": @"com.autoszuweb.AutoSZUWeb.recovery",
                                @"ProgramArguments": @[executable, @"--recover-update"],
                                @"RunAtLoad": @YES};
        if (![plist writeToFile:[NSString stringWithUTF8String:agent.c_str()] atomically:YES])
            throw std::runtime_error("无法注册升级恢复任务");
    }
}
void DisarmRecovery() { fs::remove(RecoveryAgent()); }

bool Trial(const std::function<bool()>& healthy)
{
    pid_t child;
    try { child = Spawn({Exe(),"--update-trial"}); }
    catch (const std::system_error&) { return false; }
    int status = 0;
    for (int i = 0; i < 240; ++i) {
        if (waitpid(child,&status,WNOHANG) == child) return false;
        if (healthy()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    kill(child,SIGKILL);
    while (waitpid(child,&status,0) < 0 && errno == EINTR) {}
    return false;
}

void Stage(const fs::path& payload,const fs::path& staged,const std::string& version)
{
    if (Target().string().find("/AppTranslocation/") != std::string::npos ||
        Target().string().rfind("/Volumes/",0) == 0)
        throw std::runtime_error("请从 Release 手动安装正式签名应用到本机可写目录");
    const auto mount = staged.parent_path()/"volume";
    fs::create_directory(mount);
    RunUpdateTool({"/usr/bin/hdiutil","attach","-readonly","-nobrowse","-noautoopen","-mountpoint",mount.string(),payload.string()});
    try {
        RunUpdateTool({"/usr/bin/ditto",(mount/"AutoSZUWeb.app").string(),staged.string()});
    } catch (...) {
        RunUpdateTool({"/usr/bin/hdiutil","detach",mount.string()});
        throw;
    }
    RunUpdateTool({"/usr/bin/hdiutil","detach",mount.string()});
    VerifyUpdateSignature(Target(), staged);
    @autoreleasepool {
        NSBundle* bundle = [NSBundle bundleWithPath:[NSString stringWithUTF8String:staged.c_str()]];
        const int cpu = Name() == "macOS-arm64" ? CPU_TYPE_ARM64 : CPU_TYPE_X86_64;
        if (![[bundle executableArchitectures] containsObject:@(cpu)])
            throw std::runtime_error("macOS 更新包架构不符");
    }
    if (Metadata(staged,@"CFBundleIdentifier") != "com.autoszuweb.AutoSZUWeb" ||
        Metadata(staged,@"CFBundleShortVersionString") != version)
        throw std::runtime_error("macOS 应用标识或版本不符");
}

void Install(const fs::path& staged,const fs::path&)
{
    if (renamex_np(staged.c_str(),Target().c_str(),RENAME_SWAP))
        throw std::system_error(errno,std::generic_category(),"交换应用包失败");
}
// RENAME_SWAP leaves the previous complete bundle in the candidate slot.
void Restore(const fs::path& backup) { Install(backup.parent_path()/"candidate.app",{}); }
}
