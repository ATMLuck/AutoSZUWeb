#include "app_ui.h"
#include "cli.h"
#include "config.h"
#include "commands.h"
#include "global_cli.h"
#include "resident.h"
#include "file_path.h"
#include "runtime.h"
#include "build_version.h"
#include "update.h"
#include "update_manifest.h"
#include "single_instance.h"
#include "sys.h"
#include "web.h"
#include "user_data.h"

#include <nlohmann/json.hpp>


#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <string>
#include <system_error>

namespace fs = std::filesystem;

namespace
{
    bool FirstBoot = true;
    bool updateTrial = false;
    bool explicitResident = false;

    [[noreturn]] void ExitWithMessage(const std::string& message)
    {
        if (updateTrial || explicitResident) Update::Log(message);
        else AppUI::ShowMessage(message, "提示");
        std::exit(1);
    }

    // 手动认证模式：认证一次后退出，不写配置、不注册自启动、不进入监控循环。
    int RunOneShotAuth(const std::string& account, const std::string& password)
    {
        FirstBoot = false; // 抑制首启认证弹窗，改用控制台输出。
        std::string message;
        const bool ok = Login(account, password, message);
        if (PrepareCliConsole())
            std::cout << (ok ? "认证成功: " : "认证失败: ") << message << '\n';
        else
            AppUI::ShowMessage(message, ok ? "认证成功" : "认证失败");
        return ok ? 0 : 1;
    }

    // 修改 setting.json 的后台自动认证开关（跳过单实例守卫，可与常驻实例并存）。
    // 运行中的常驻实例在每个监控周期重新读取该字段，约 10 秒内应用。
    int RunSetAutoAuth(bool enabled)
    {
        const fs::path configPath = GetConfigPath();
        if (configPath.empty())
        {
            AppUI::ShowMessage("无法确定配置文件路径。");
            return 1;
        }
        if (!fs::exists(configPath) || !fs::is_regular_file(configPath))
        {
            const std::string message = "尚未完成首次配置，请先启动程序完成配置。";
            if (PrepareCliConsole())
                std::cerr << message << '\n';
            else
                AppUI::ShowMessage(message);
            return 1;
        }

        std::string error;
        const auto maintenance = Update::WaitForMaintenance();
        if (!maintenance) error = "正在维护，请稍后重试";
        if (!maintenance || !Config::WriteAutoAuthEnabled(configPath, enabled, error))
        {
            const std::string message = "修改配置失败：" + error;
            if (PrepareCliConsole())
                std::cerr << message << '\n';
            else
                AppUI::ShowMessage(message);
            return 1;
        }

        // 探测常驻实例是否在运行，用于提示生效时机。
        const bool residentRunning = Resident::Running().value_or(false);

        std::string report =
            enabled ? "已开启后台自动认证。" : "已关闭后台自动认证。";
        if (residentRunning)
            report += "\n运行中的实例将在下一次检测（约 10 秒内）应用该设置。";
        if (PrepareCliConsole())
            std::cout << report << '\n';
        else
            AppUI::ShowMessage(report);
        return 0;
    }

    // 卸载模式：确认后移除自启动、共享数据与平台痕迹（含程序本体）。
    int RunUninstall()
    {
        if (AppUI::ShowMessage(
                "确定要从本机完全卸载 AutoSZUWeb 吗？\n\n"
                "将删除：开机自启动设置、配置文件与日志、凭据密钥以及程序本体。",
                "卸载确认", true) == AppUI::Button::Cancel)
            return 0;

        std::string error;
        const bool ok = Commands::Uninstall(error);
        const std::string report =
            ok ? std::string("卸载完成。") : "卸载未完成：" + error;
        if (PrepareCliConsole())
            std::cout << report << '\n';
        else
            AppUI::ShowMessage(report, "卸载");
        return ok ? 0 : 1;
    }

    void RefreshGlobalCli()
    {
        try { GlobalCli::SetEnabled(std::nullopt); }
        catch (const std::exception& error) { Update::Log(error.what()); }
    }

    void RunMainLoop()
    {
        const fs::path loginPath = GetConfigLocation();
        std::string account, password;
        try { Config::LoadCredentials(loginPath, account, password); }
        catch (const std::exception& error) { ExitWithMessage(error.what()); }
        try { Commands::RefreshAutoStart(); }
        catch (const std::exception& error) { Update::Log(error.what()); }
        Resident::Control control;
#ifdef _WIN32
        if (updateTrial)
        {
            Update::ConfirmStartup();
            RefreshGlobalCli();
            FirstBoot = false;
        }
#endif

        // AutoAuth 字段控制是否后台自动认证（默认开启）。关闭时启动不认证，
        // 常驻循环保持静默；每个周期重新读取字段，运行中修改即可生效。
        const bool autoAuthEnabled = Config::ReadAutoAuthEnabled(loginPath);
        const bool online = autoAuthEnabled && Login(account, password);
        FirstBoot = false;

        std::future<bool> update;
        if (!updateTrial)
            update = std::async(std::launch::async, Update::CheckAtStartup);
        Runtime::MonitorCallbacks callbacks;
        callbacks.login = [&] {
            return Config::ReadAutoAuthEnabled(loginPath) &&
                Login(account, password);
        };
        callbacks.networkCheck = [&] {
            // 关闭时视为在线以保持静默；重新开启后恢复真实探测，
            // 若此时实际离线则转入离线态并在下一周期自动认证。
            return !Config::ReadAutoAuthEnabled(loginPath) || NetworkCheck();
        };
        callbacks.sleep = [&](std::chrono::milliseconds duration) { control.Wait(duration); };
        bool restart = false;
        callbacks.shouldStop = [&] {
            if (restart || control.ShouldStop()) return true;
            if (!update.valid() || update.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return false;
            restart = update.get();
            return restart;
        };
        Runtime::RunMonitorLoop(
            online ? Runtime::ConnectionState::Online
                   : Runtime::ConnectionState::Offline,
            callbacks);
    }

    void ConfigureNewUser()
    {
        const fs::path desktop = GetDesktopPath();
        if (desktop.empty())
            ExitWithMessage("无法确定桌面路径。");
        const fs::path inputPath = desktop / "userdata.txt";

        if (!fs::exists(inputPath) || !fs::is_regular_file(inputPath))
        {
            if (AppUI::ShowMessage(
                    "请打开桌面上的 userdata.txt 文件，并按照文件内提示写入校园卡号和统一身份认证平台密码，然后重新启动本程序。",
                    "提示", true) == AppUI::Button::Cancel)
                std::exit(0);

            std::error_code error;
            fs::create_directories(desktop, error);
            std::string fileError;
            if (!UserData::CreateTemplate(inputPath, fileError))
                ExitWithMessage(fileError + "。macOS 首次使用时请允许访问桌面文件夹。");
            return;
        }

        std::string account;
        std::string password;
        std::string fileError;
        if (!UserData::ReadCredentials(inputPath, account, password, fileError))
            ExitWithMessage(fileError + "。");

        try { Config::SaveCredentials(GetConfigLocation(), account, password); }
        catch (const std::exception& error) { ExitWithMessage(error.what()); }
        std::string removeError;
        if (!UserData::RemoveFile(inputPath, removeError))
            AppUI::ShowMessage(removeError +
                "。请关闭正在占用该文件的程序后手动删除。", "提示");
        RunMainLoop();
    }
}

// 供 web.cpp 控制首次认证弹窗。
bool IsFirstBoot()
{
    return FirstBoot;
}

int main(int argc, char* argv[]) try
{
    const auto args = GetUtf8Arguments(argc, argv);
#ifdef _WIN32
    if (args.size() == 1 && args.front() == "--apply-update") return Update::Apply(false);
    if (args.size() == 1 && args.front() == "--recover-update") return Update::Apply(true);
    updateTrial = args.size() == 1 && args.front() == "--update-trial";
    if (updateTrial && !Update::TrialIsExpected()) return 1;
#elif defined(__APPLE__)
    if (args.size() == 2 && args.front() == "--show-update")
    {
        if (Update::ParseVersion(args[1]) > Update::ParseVersion(Build::Version))
            AppUI::ShowMessage("发现新版本 " + args[1] + "（当前 v" + Build::Version +
                "）。\n请前往 GitHub Releases 查看并手动更新。", "AutoSZUWeb 更新");
        return 0;
    }
#endif
    explicitResident = args.size() == 1 && args.front() == "--resident-start";
    const Cli::Parsed parsed = updateTrial || explicitResident ? Cli::Parsed{} : Cli::Parse(args);
    if (parsed.action == Cli::Action::Version || parsed.action == Cli::Action::CheckUpdate)
    {
        auto message = parsed.action == Cli::Action::Version ? std::string(Build::Version) : Update::Check();
        if (PrepareCliConsole()) std::cout << message << '\n';
        else AppUI::ShowMessage(message);
        return 0;
    }

    if (parsed.action == Cli::Action::Help)
    {
        if (PrepareCliConsole())
            Cli::PrintUsage(std::cout, parsed.command);
        return 0;
    }
    if (parsed.action == Cli::Action::UsageError)
    {
        if (PrepareCliConsole()) return Commands::UsageError(parsed.json);
        return 2;
    }
    if (parsed.action == Cli::Action::Command)
    {
        FirstBoot = false;
        return Commands::Run(parsed);
    }
    if (parsed.action == Cli::Action::Uninstall)
        return RunUninstall();
    if (parsed.action == Cli::Action::OneShotAuth)
        return RunOneShotAuth(parsed.account, parsed.password);
    if (parsed.action == Cli::Action::SetAutoAuth)
        return RunSetAutoAuth(parsed.autoAuthEnabled);

#ifndef _WIN32
    if (args.empty() && Resident::LaunchFromTerminal(argv[0])) return 0;
#endif

    const fs::path configPath = GetConfigPath();
    if (configPath.empty())
        ExitWithMessage("无法确定配置文件路径。");


    std::unique_ptr<Runtime::SingleInstanceGuard> maintenance;
    if (!updateTrial)
    {
        maintenance = Update::WaitForMaintenance();
        if (!maintenance) return 0;
#ifdef _WIN32
        if (Update::RecoverAtStartup() || Update::Platform::RouteStartup(explicitResident)) return 0;
#endif
    }
    Resident::ClearStaleReadiness();
    Runtime::SingleInstanceGuard instanceGuard(
        configPath.parent_path() / "AutoSZUWeb.instance.lock");
    if (!instanceGuard.IsPrimary()) return 0;
    if (!updateTrial) RefreshGlobalCli();
    maintenance.reset();
    if (explicitResident) FirstBoot = false;

    if (fs::exists(configPath) && fs::is_regular_file(configPath))
        RunMainLoop();
    else if (!updateTrial && !explicitResident)
        ConfigureNewUser();
    else return 1;
    return 0;
}
catch (const std::exception& error)
{
    if (PrepareCliConsole()) std::cerr << error.what() << '\n';
    else if (explicitResident || updateTrial) Update::Log(error.what());
    else AppUI::ShowMessage(error.what());
    return 1;
}
