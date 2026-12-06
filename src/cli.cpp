#include "cli.h"

#include <ostream>
#include <algorithm>
#include <charconv>
#include <iterator>
#include <string_view>

namespace Cli
{
    namespace
    {
        Parsed ParseCommand(const std::vector<std::string>& args)
        {
            Parsed parsed;
            parsed.action = Action::UsageError;
            auto begin = args.begin() + 1;
            auto end = args.end();
            if (begin != end && args.back() == "--json")
            {
                parsed.json = true;
                --end;
            }
            const std::vector<std::string> words(begin, end);
            const auto knownGroup = [](const std::string& name) {
                const std::string_view groups[] = {"auth", "config", "resident", "network", "status",
                    "autostart", "logs", "update", "path", "version", "uninstall"};
                return std::find(std::begin(groups), std::end(groups), name) != std::end(groups);
            };
            if (words.empty() || words.front() == "help" || words.back() == "--help")
            {
                if (parsed.json) return parsed;
                if (words.empty() || words == std::vector<std::string>{"help"} ||
                    words == std::vector<std::string>{"--help"})
                    parsed.action = Action::Help;
                else if ((words.size() == 2 && (words.front() == "help" || words.back() == "--help")) ||
                         (words.size() == 3 && words.back() == "--help"))
                {
                    const auto& group = words[words.front() == "help" ? 1 : 0];
                    if (!knownGroup(group)) return parsed;
                    if (words.size() == 3)
                    {
                        const auto result = ParseCommand({"--cli", group, words[1]});
                        const auto option = group + " " + words[1];
                        if (result.action != Action::Command && option != "config auto-auth" &&
                            option != "config set-credentials") return parsed;
                    }
                    parsed.action = Action::Help;
                    parsed.command = group;
                }
                return parsed;
            }
            parsed.command = words.front();
            size_t i = 1;
            if (parsed.command == "config" || parsed.command == "resident" ||
                parsed.command == "network" || parsed.command == "autostart" ||
                parsed.command == "logs" || parsed.command == "update" || parsed.command == "path")
            {
                if (i == words.size()) return parsed;
                parsed.command += " " + words[i++];
            }
            const auto& command = parsed.command;
            if (command == "config set-credentials" || command == "auth")
            {
                if (command == "auth" && i < words.size() && words[i] == "--saved")
                    ++i;
                else
                {
                    if (words.size() - i < 2 || words[i++] != "--account" ||
                        words[i].empty() || words[i].front() == '-') return parsed;
                    parsed.account = words[i++];
                    if (i < words.size() && words[i] == "--password-stdin")
                    {
                        parsed.passwordStdin = true;
                        ++i;
                    }
                }
            }
            else if (command == "config auto-auth")
            {
                if (i == words.size() || (words[i] != "on" && words[i] != "off")) return parsed;
                parsed.autoAuthEnabled = words[i++] == "on";
            }
            else if (command == "logs auth" || command == "logs update")
            {
                bool haveTail = false;
                while (i < words.size())
                {
                    const auto& option = words[i++];
                    if (i == words.size()) return parsed;
                    const auto& value = words[i++];
                    if (option == "--tail" && !haveTail)
                    {
                        const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed.tail);
                        if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
                            parsed.tail < 1 || parsed.tail > 1000) return parsed;
                        haveTail = true;
                    }
                    else if (option == "--date" && command == "logs auth" && parsed.date.empty())
                    {
                        if (value.size() != 10 || value[4] != '-' || value[7] != '-') return parsed;
                        for (size_t j = 0; j < value.size(); ++j)
                            if (j != 4 && j != 7 && (value[j] < '0' || value[j] > '9')) return parsed;
                        const int year = std::stoi(value.substr(0, 4));
                        const int month = std::stoi(value.substr(5, 2));
                        const int day = std::stoi(value.substr(8, 2));
                        const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
                        const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
                        if (!year || month < 1 || month > 12 || day < 1 ||
                            day > days[month - 1] + (month == 2 && leap)) return parsed;
                        parsed.date = value;
                    }
                    else return parsed;
                }
            }
            else if (command == "uninstall")
            {
                if (i < words.size() && words[i] == "--yes")
                {
                    parsed.yes = true;
                    ++i;
                }
            }
            else
            {
                const std::string_view allowed[] = {
                    "version", "status", "config show", "resident start", "resident stop",
                    "resident restart", "network check", "autostart status", "autostart enable",
                    "autostart disable", "update check", "path status", "path enable", "path disable"
                };
                if (std::find(std::begin(allowed), std::end(allowed), command) == std::end(allowed))
                    return parsed;
            }
            if (i == words.size()) parsed.action = Action::Command;
            return parsed;
        }

        bool IsOption(const std::string& argument)
        {
            return argument.size() >= 2 && argument[0] == '-';
        }

        bool EqualsIgnoreCase(const std::string& text, const char* literal)
        {
            if (text.size() != std::string(literal).size())
                return false;
            for (size_t i = 0; i < text.size(); ++i)
            {
                char c = text[i];
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
                if (c != literal[i])
                    return false;
            }
            return true;
        }
    }

    Parsed Parse(const std::vector<std::string>& args)
    {
        if (!args.empty() && args.front() == "--cli") return ParseCommand(args);
        Parsed parsed;
        if (args.empty())
        {
            parsed.action = Action::NormalStartup;
            return parsed;
        }

        if (args.size() == 1)
        {
            if (args[0] == "status")
            {
                parsed.action = Action::Command;
                parsed.command = "status";
            }
            else if (args[0] == "--uninstall")
                parsed.action = Action::Uninstall;
            else if (args[0] == "--version")
                parsed.action = Action::Version;
            else if (args[0] == "--check-update")
                parsed.action = Action::CheckUpdate;
            else if (args[0] == "--help" || args[0] == "-h")
                parsed.action = Action::Help;
            else
                parsed.action = Action::UsageError;
            return parsed;
        }

        if (args.size() == 2 && args[0] == "--auto")
        {
            if (EqualsIgnoreCase(args[1], "true"))
            {
                parsed.action = Action::SetAutoAuth;
                parsed.autoAuthEnabled = true;
            }
            else if (EqualsIgnoreCase(args[1], "false"))
            {
                parsed.action = Action::SetAutoAuth;
                parsed.autoAuthEnabled = false;
            }
            else
                parsed.action = Action::UsageError;
            return parsed;
        }

        if (args.size() == 2 && !IsOption(args[0]) && !IsOption(args[1]))
        {
            parsed.action = Action::OneShotAuth;
            parsed.account = args[0];
            parsed.password = args[1];
            return parsed;
        }

        parsed.action = Action::UsageError;
        return parsed;
    }

    void PrintUsage(std::ostream& output, const std::string& group)
    {
        if (!group.empty())
        {
            const char* detail = nullptr;
            if (group == "auth") detail = "auth --saved | --account 卡号 [--password-stdin]";
            else if (group == "config") detail = "config show | auto-auth on|off | set-credentials --account 卡号 [--password-stdin]";
            else if (group == "resident") detail = "resident start|stop|restart";
            else if (group == "network") detail = "network check";
            else if (group == "autostart") detail = "autostart status|enable|disable";
            else if (group == "path") detail = "path status|enable|disable";
            else if (group == "logs") detail = "logs auth [--date YYYY-MM-DD] [--tail N] | update [--tail N]";
            else if (group == "update") detail = "update check";
            else if (group == "uninstall") detail = "uninstall [--yes]";
            output << "用法: AutoSZUWeb --cli " << (detail ? detail : group.c_str()) << " [--json]\n";
            return;
        }
        output
            << "用法: AutoSZUWeb [选项] [卡号 密码]\n"
            << "\n"
            << "  (无参数)        后台常驻模式：首次配置并自动认证、监控网络状态\n"
            << "  卡号 密码       手动认证一次后退出（成功退出码 0，失败 1）\n"
            << "  --auto true|false\n"
            << "                  开启/关闭后台自动认证（写入 setting.json，\n"
            << "                  运行中的实例约 10 秒内生效；手动认证不受影响）\n"
            << "  --uninstall     从本机完全卸载（自启动、配置、日志、密钥与程序本体）\n"
            << "  --check-update  查询 GitHub 最新正式版本\n"
            << "  --version       显示当前软件版本\n"
            << "  --help, -h      显示本帮助\n"
            << "\n用法: AutoSZUWeb --cli <命令> [选项] [--json]\n"
            << "  config show | auto-auth on|off | set-credentials --account 卡号 [--password-stdin]\n"
            << "  auth --saved | --account 卡号 [--password-stdin]\n"
            << "  resident start|stop|restart\n"
            << "  status                 查看本机状态，也可直接使用 AutoSZUWeb status\n"
            << "  network check          探测当前连接\n"
            << "  autostart status|enable|disable\n"
            << "  path status|enable|disable\n"
            << "  logs auth [--date YYYY-MM-DD] [--tail N] | update [--tail N]\n"
            << "  update check | version | uninstall [--yes] | help\n";
    }
}
