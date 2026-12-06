#include "../global_cli.h"
#include "config.h"
#include "sys.h"

#include <nlohmann/json.hpp>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <sys/mount.h>
#include <pwd.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace
{
    const std::string Snippet =
        "# >>> AutoSZUWeb CLI >>>\n"
        "case \":$PATH:\" in *\":$HOME/.local/bin:\"*) ;;\n"
        "  *) export PATH=\"${PATH:+$PATH:}$HOME/.local/bin\" ;;\n"
        "esac\n"
        "# <<< AutoSZUWeb CLI <<<\n";

    fs::path ShellProfile(const fs::path& home)
    {
        const char* shell = std::getenv("SHELL");
        if (!shell || !*shell)
        {
            const auto* user = getpwuid(getuid());
            if (user) shell = user->pw_shell;
        }
        if (!shell) return {};
        const auto name = fs::path(shell).filename();
        if (name == "zsh")
        {
            const char* zdotdir = std::getenv("ZDOTDIR");
            return (zdotdir && *zdotdir ? fs::u8path(zdotdir) : home) / ".zprofile";
        }
        if (name == "bash")
        {
            for (auto name : {".bash_profile", ".bash_login", ".profile"})
                if (fs::exists(home / name)) return home / name;
            return home / ".bash_profile";
        }
        return {};
    }

    std::string ProfileContents(const fs::path& path)
    {
        if (!fs::exists(path)) return {};
        if (!fs::is_regular_file(path)) throw std::runtime_error("shell 配置不是普通文件");
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("无法读取 shell 配置");
        return {std::istreambuf_iterator<char>(input), {}};
    }

    fs::path ResolvedCommand()
    {
        const char* variable = std::getenv("PATH");
        std::istringstream paths(variable ? variable : "");
        std::string entry;
        while (std::getline(paths, entry, ':'))
        {
            const auto candidate = fs::u8path(entry) / "AutoSZUWeb";
            std::error_code error;
            if (fs::is_regular_file(candidate, error) && access(candidate.c_str(), X_OK) == 0)
                return fs::canonical(candidate);
        }
        return {};
    }
}

GlobalCli::Json GlobalCli::PlatformEntry(std::optional<bool> enabled, Json& state,
                                         const std::function<void()>& save)
{
    const char* homeValue = std::getenv("HOME");
    if (const char* root = std::getenv("AUTOSZUWEB_DATA_ROOT"); root && *root)
        if (const char* testHome = std::getenv("AUTOSZUWEB_CLI_TEST_ENVIRONMENT"); testHome && *testHome)
            homeValue = testHome;
    if (!homeValue || !*homeValue) throw std::runtime_error("无法确定用户主目录");
    const auto home = fs::u8path(homeValue);
    const auto link = home / ".local" / "bin" / "AutoSZUWeb";
    const auto target = CliExecutablePath();
    const auto owned = fs::u8path(state.value("link_target", std::string{}));
    const auto previous = fs::u8path(state.value("link_previous_target", std::string{}));
    const auto current = [&] {
        return fs::is_symlink(link) ? fs::read_symlink(link) : fs::path{};
    };
    const auto isRegistered = [&] {
        std::error_code error;
        return fs::equivalent(link, target, error);
    };
    std::string hint;
    if (enabled && *enabled)
    {
        struct statfs volume{};
        const auto parent = target.parent_path();
        if (parent.filename() != "MacOS" || parent.parent_path().filename() != "Contents" ||
            parent.parent_path().parent_path().extension() != ".app" ||
            target.u8string().find("/AppTranslocation/") != std::string::npos ||
            statfs(target.c_str(), &volume) != 0 || (volume.f_flags & MNT_RDONLY))
            throw std::runtime_error("请将 AutoSZUWeb.app 移到本地应用目录后重新启动");
        if (!isRegistered())
        {
            const auto original = current();
            if (fs::exists(fs::symlink_status(link)) &&
                (original.empty() || (original != owned && original != previous)))
                throw std::runtime_error("用户 bin 已有同名入口：" + link.u8string());
            fs::create_directories(link.parent_path());
            const auto staged = link.parent_path() / (".AutoSZUWeb." + std::to_string(std::random_device{}()));
            state["link_previous_target"] = original.u8string();
            state["link_target"] = target.u8string();
            save();
            try
            {
                fs::create_symlink(target, staged);
                fs::rename(staged, link);
            }
            catch (...)
            {
                std::error_code ignored;
                if (fs::is_symlink(staged, ignored) && fs::read_symlink(staged, ignored) == target)
                    fs::remove(staged, ignored);
                state["link_target"] = original.u8string();
                save();
                throw;
            }
            state.erase("link_previous_target");
            save();
        }
        auto profile = ShellProfile(home);
        if (!profile.empty())
        {
            profile = fs::weakly_canonical(profile);
            auto contents = ProfileContents(profile);
            if (contents.find(Snippet) == std::string::npos)
            {
                if (contents.find("# >>> AutoSZUWeb CLI >>>") != std::string::npos)
                    throw std::runtime_error("shell 配置中的 AutoSZUWeb 片段已被修改");
                const auto previous = fs::u8path(state.value("profile", std::string{}));
                if (!previous.empty() && previous != profile)
                    throw std::runtime_error("登录 shell 配置已变更，请先关闭再开启终端入口");
                state["profile"] = profile.u8string();
                state["profile_created"] = !fs::exists(profile);
                auto fragment = Snippet;
                if (!contents.empty() && contents.back() != '\n') fragment.insert(0, "\n");
                state["profile_fragment"] = fragment;
                save();
                Config::WriteAtomic(profile, contents + fragment);
            }
        }
        else hint = "请在当前 shell 的登录配置中将 ~/.local/bin 加入 PATH";
    }
    else if (enabled)
    {
        if (!current().empty() && (current() == owned || current() == previous)) fs::remove(link);
        state.erase("link_target");
        state.erase("link_previous_target");
        const auto profile = fs::u8path(state.value("profile", std::string{}));
        const auto fragment = state.value("profile_fragment", std::string{});
        if (!profile.empty() && !fragment.empty())
        {
            auto contents = ProfileContents(profile);
            const auto start = contents.find(fragment);
            // Keep a shared bin on PATH if it already serves other commands.
            const bool shared = fs::exists(link.parent_path()) && !fs::is_empty(link.parent_path());
            if (!shared && start != std::string::npos && !fs::is_symlink(profile))
            {
                contents.erase(start, fragment.size());
                if (contents.empty() && state.value("profile_created", false)) fs::remove(profile);
                else Config::WriteAtomic(profile, contents);
                state.erase("profile");
                state.erase("profile_fragment");
                state.erase("profile_created");
            }
        }
        save();
    }
    const auto resolved = ResolvedCommand();
    if (hint.empty() && resolved != target)
        hint = resolved.empty() ? "请重新打开登录终端" : "PATH 中的同名程序优先，请检查命令解析顺序";
    return {{"target", target.u8string()}, {"registered", isRegistered()},
            {"visible", resolved == target}, {"resolved", resolved.u8string()}, {"hint", hint}};
}
