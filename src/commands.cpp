#include "commands.h"
#include "build_version.h"
#include "config.h"
#include "file_path.h"
#include "global_cli.h"
#include "network.h"
#include "resident.h"
#include "sys.h"
#include "uninstall.h"
#include "update.h"
#include "web.h"

#include <nlohmann/json.hpp>
#include <ctime>
#include <deque>
#include <fstream>
#include <iostream>
#include <regex>

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace
{
    struct Failure : std::runtime_error
    {
        const char* code;
        int status;
        Failure(const char* id, const char* message, int exitCode = 1)
            : std::runtime_error(message), code(id), status(exitCode) {}
    };

    fs::path RequireConfig()
    {
        const auto config = GetConfigLocation();
        if (!fs::is_regular_file(config))
            throw Failure("config_missing", "请先配置账号");
        return config;
    }

    Json ConfigStatus()
    {
        const auto location = GetConfigLocation();
        if (location.empty()) throw Failure("path_unavailable", "无法确定配置路径");
        Json report = {{"config_path", location.u8string()}, {"config_exists", fs::exists(location)},
                       {"credentials_saved", false}, {"credentials_verified", nullptr},
                       {"auto_auth", true}, {"autostart_enabled", true}};
        if (report["config_exists"] == true)
        {
            const auto data = Config::Read(location);
            report["credentials_saved"] = data.contains("Account") && data.at("Account").is_string() &&
                data.contains("Password") && data.at("Password").is_string();
            const auto autoAuth = data.find("AutoAuth");
            report["auto_auth"] = autoAuth != data.end() && autoAuth->is_boolean() ? *autoAuth : Json(true);
            report["autostart_enabled"] = data.value("AutoStart", true);
        }
#ifdef _WIN32
        report["legacy_config_pending"] = report["config_exists"] == false &&
            fs::is_regular_file(GetUsersFolderPath() / "autoWEB.json");
#endif
        return report;
    }

    std::string Password(const Cli::Parsed& parsed)
    {
        std::string password;
        if (parsed.passwordStdin)
        {
            if (CliInputIsTerminal() || !std::getline(std::cin, password))
                throw Failure("password_input", "请用管道或重定向提供一行密码", 2);
            if (!password.empty() && password.back() == '\r') password.pop_back();
            if (std::cin.peek() != std::char_traits<char>::eof())
                throw Failure("password_input", "标准输入只能包含一行密码", 2);
        }
        else
        {
            if (parsed.json || !CliInputIsTerminal())
                throw Failure("password_required", "请提供 --password-stdin", 2);
            std::cerr << "密码： " << std::flush;
            try { password = ReadCliPassword(); }
            catch (...) { std::cerr << '\n'; throw; }
            std::cerr << '\n';
        }
        if (password.empty() || password.size() > 4096 || password.find('\0') != password.npos)
            throw Failure("invalid_password", "密码为空、过长或包含空字节", 2);
        try { (void)Json(password).dump(); }
        catch (const Json::exception&) { throw Failure("invalid_password", "密码须为 UTF-8 文本", 2); }
        return password;
    }

    Runtime::SingleInstanceGuard AutoStartLock()
    {
        return Runtime::SingleInstanceGuard(GetDataDirectory() / "autostart.lock");
    }

    Json AutoStart(const std::string& action)
    {
        if (action != "autostart status")
        {
            auto guard = AutoStartLock();
            if (!guard.IsPrimary()) throw Failure("busy", "自启动设置正在修改，请重试");
            const bool enabled = action == "autostart enable";
            Config::Modify(RequireConfig(), false, [enabled](Json& config) { config["AutoStart"] = enabled; });
            try { ApplyAutoStart(enabled); }
            catch (const std::exception&) {
                throw Failure("autostart_mismatch", "偏好已保存，系统自启登记更新失败，请重试");
            }
        }
        return {{"enabled", ConfigStatus()["autostart_enabled"]}, {"registered", IsAutoStartRegistered()}};
    }

    std::string LocalDate()
    {
        const auto now = std::time(nullptr);
        std::tm date{};
#ifdef _WIN32
        localtime_s(&date, &now);
#else
        localtime_r(&now, &date);
#endif
        char buffer[16]{};
        std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &date);
        return buffer;
    }

    Json ReadLog(const Cli::Parsed& parsed)
    {
        const bool auth = parsed.command == "logs auth";
        const auto root = GetDataDirectory();
        if (root.empty()) throw Failure("path_unavailable", "无法确定日志路径");
        const auto path = root / "logs" / (auth ?
            "auth_" + (parsed.date.empty() ? LocalDate() : parsed.date) + ".log" : "update.log");
        if (!fs::exists(path)) return {{"log_path", path.u8string()}, {"lines", Json::array()}};
        if (!fs::is_regular_file(path)) throw Failure("log_read", "日志路径不是普通文件");
        std::ifstream input(path, std::ios::binary);
        if (!input) throw Failure("log_read", "无法读取日志");
        static const std::regex authPrefix(
            R"(^\[[0-9-]{10} [0-9:]{8}\] 方式=(SRun\(教学区\)|ePortal\(宿舍区\)|SRun→ePortal|初始化) 结果=(成功|失败))");
        static const std::regex updatePrefix(R"(^[0-9]+ (升级成功|新版启动失败，已回滚至) v?[0-9]+\.[0-9]+\.[0-9]+$)");
        std::deque<std::string> lines;
        std::string line;
        while (std::getline(input, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::smatch safe;
            if (std::regex_search(line, safe, auth ? authPrefix : updatePrefix))
                lines.push_back(safe[0].str());
            else lines.emplace_back("此行含自由文本，可在本机日志文件中查看");
            if (lines.size() > parsed.tail) lines.pop_front();
        }
        if (input.bad()) throw Failure("log_read", "日志读取中断");
        return {{"log_path", path.u8string()}, {"lines", lines}};
    }

    Json Execute(const Cli::Parsed& parsed)
    {
        const auto& command = parsed.command;
        if (command == "version") return {{"version", Build::Version}};
        if (command == "config show") return ConfigStatus();
        if (command == "status")
        {
            auto result = ConfigStatus();
            const auto running = Resident::Running();
            result["running"] = running ? Json(*running) : Json(nullptr);
            if (!running) result["running_hint"] = "无法读取单实例锁";
            result["ready"] = running ? Json(Resident::Ready()) : Json(nullptr);
            result["autostart_registered"] = IsAutoStartRegistered();
            result["global_cli"] = GlobalCli::Status();
            return result;
        }
        if (command == "auth" || command == "config set-credentials")
        {
            auto account = parsed.account;
            std::string password;
            if (account.empty()) Config::LoadCredentials(RequireConfig(), account, password);
            else password = Password(parsed);
            if (command == "auth")
            {
                std::string message;
                if (!Login(account, password, message)) throw Failure("auth_failed", "校园网认证失败");
                return {{"authenticated", true}};
            }
            auto maintenance = Update::WaitForMaintenance();
            if (!maintenance) throw Failure("busy", "正在维护，请稍后重试");
            Config::SaveCredentials(GetConfigPath(), account, password);
            return {{"credentials_saved", true}, {"restart_required", Resident::Running().value_or(false)}};
        }
        if (command == "config auto-auth")
        {
            auto maintenance = Update::WaitForMaintenance();
            if (!maintenance) throw Failure("busy", "正在维护，请稍后重试");
            std::string error;
            if (!Config::WriteAutoAuthEnabled(RequireConfig(), parsed.autoAuthEnabled, error))
                throw std::runtime_error(error);
            return {{"auto_auth", parsed.autoAuthEnabled}};
        }
        if (command == "network check")
        {
            if (!NetworkCheck()) throw Failure("network_unreachable", "网络探测不可达");
            return {{"reachable", true}};
        }
        if (command == "update check") return Update::CheckDetails();
        if (command.rfind("logs ", 0) == 0) return ReadLog(parsed);
        if (command == "path status") return GlobalCli::Status();
        if (command == "path enable" || command == "path disable")
        {
            auto maintenance = Update::WaitForMaintenance();
            if (!maintenance) throw Failure("busy", "正在维护，请稍后重试");
            return GlobalCli::SetEnabled(command == "path enable");
        }
        if (command.rfind("autostart ", 0) == 0)
        {
            if (command == "autostart status") return AutoStart(command);
            auto maintenance = Update::WaitForMaintenance();
            if (!maintenance) throw Failure("busy", "正在维护，请稍后重试");
            return AutoStart(command);
        }
        if (command.rfind("resident ", 0) == 0)
        {
            if (command != "resident start")
            {
                auto maintenance = Update::WaitForMaintenance();
                if (!maintenance) throw Failure("busy", "正在维护，请稍后重试");
                Resident::Stop();
            }
            if (command != "resident stop") Resident::Start();
            return {{"running", command != "resident stop"}};
        }
        if (command == "uninstall")
        {
            if (!parsed.yes)
            {
                if (parsed.json || !CliInputIsTerminal())
                    throw Failure("confirmation_required", "非交互卸载需要 --yes", 2);
                std::cerr << "将删除程序、自启动、命令入口与数据目录 " << GetDataDirectory().u8string()
                    << "，以及桌面凭据文件。确认卸载？[y/N] " << std::flush;
                std::string choice;
                if (!std::getline(std::cin, choice) || (choice != "y" && choice != "Y"))
                    return {{"cancelled", true}};
            }
            std::string error;
            if (!Commands::Uninstall(error)) throw std::runtime_error(error);
            return {{"uninstalled", true},
#ifdef _WIN32
                    {"hint", "如程序仍在使用，Windows 将在进程退出后或重启时完成删除"}
#else
                    {"hint", "已清理受管理的本地安装和用户数据"}
#endif
            };
        }
        throw Failure("usage", "参数无效", 2);
    }

    void PrintText(const Json& data)
    {
        if (data.size() == 1 && data.contains("version")) { std::cout << data["version"].get<std::string>() << '\n'; return; }
        if (data.value("authenticated", false)) { std::cout << "校园网认证成功。\n"; return; }
        if (data.value("cancelled", false)) { std::cout << "已取消卸载。\n"; return; }
        if (data.value("restart_required", false))
            std::cout << "凭据已保存。执行 AutoSZUWeb --cli resident restart 加载新凭据。\n";
        for (const auto& value : data.items())
        {
            if (value.key() == "lines")
            {
                for (const auto& line : value.value()) std::cout << line.get<std::string>() << '\n';
            }
            else if (value.value().is_string())
            {
                const auto text = value.value().get<std::string>();
                if (!text.empty()) std::cout << value.key() << " = " << text << '\n';
            }
            else std::cout << value.key() << " = " << value.value().dump() << '\n';
        }
    }

    int ReportError(bool json, const char* code, const char* message, int status)
    {
        if (json)
            std::cout << Json{{"ok", false}, {"error", {{"code", code}, {"message", message}}}}
                .dump(-1, ' ', false, Json::error_handler_t::replace) << '\n';
        else std::cerr << message << '\n';
        return status;
    }
}

namespace Commands
{
    int Run(const Cli::Parsed& parsed)
    {
        PrepareCliConsole();
        if (parsed.json || !CliInputIsTerminal()) DisableCliSystemPrompts();
        try
        {
            const auto data = Execute(parsed);
            if (parsed.json)
                std::cout << Json{{"ok", true}, {"data", data}}
                    .dump(-1, ' ', false, Json::error_handler_t::replace) << '\n';
            else PrintText(data);
            return 0;
        }
        catch (const Failure& error) { return ReportError(parsed.json, error.code, error.what(), error.status); }
        catch (const Json::exception&) { return ReportError(parsed.json, "format_error", "返回数据或配置格式错误", 1); }
#ifdef _WIN32
        catch (const std::system_error& error)
        {
            const auto message = "系统操作失败，错误码 " + std::to_string(error.code().value());
            return ReportError(parsed.json, "system_error", message.c_str(), 1);
        }
#endif
        catch (const std::exception& error) { return ReportError(parsed.json, "operation_failed", error.what(), 1); }
    }

    int UsageError(bool json)
    {
        if (!json)
        {
            std::cerr << "参数无效。\n";
            Cli::PrintUsage(std::cerr);
            return 2;
        }
        return ReportError(true, "usage", "参数无效", 2);
    }

    bool Uninstall(std::string& error)
    {
        try
        {
            const auto maintenance = Update::WaitForMaintenance();
            if (!maintenance) throw Failure("busy", "正在维护，请稍后重试");
#ifdef _WIN32
            if (fs::exists(Update::Directory() / "pending"))
                throw Failure("update_pending", "更新尚待恢复，请稍后重试");
#endif
            Resident::Stop();
            GlobalCli::Remove();
            ApplyAutoStart(false);
            return Uninstall::RemoveAll(error);
        }
        catch (const std::exception& failure)
        {
            error = failure.what();
            return false;
        }
    }

    void RefreshAutoStart()
    {
        auto guard = AutoStartLock();
        if (!guard.IsPrimary()) return;
        ApplyAutoStart(Config::Read(GetConfigLocation()).value("AutoStart", true));
    }
}
