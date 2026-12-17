# AutoSZUWeb

<p align="center">
  <img src="https://img.shields.io/badge/Platform-Windows%20%7C%20macOS-blue" alt="Platform">
  <img src="https://img.shields.io/badge/Language-C%2B%2B17-%23f34b7d?logo=c%2B%2B" alt="Language">
  <img src="https://img.shields.io/badge/License-MIT-green" alt="License">
  <img src="https://img.shields.io/badge/SZU-Campus%20Network-orange" alt="SZU">
</p>

AutoSZUWeb 是深圳大学校园网自动认证客户端。配置账号后，程序可常驻后台探测连通性，断网时先尝试教学／办公区 SRun 认证，失败后回退到宿舍区 ePortal。支持终端配置、单次认证、常驻管理和诊断。

[下载发布版本](https://github.com/ATMLuck/AutoSZUWeb/releases/latest) · [使用指南](docs/user_manual.md) · [架构及 API 说明](docs/Architecture_and_API.md)

## 安装与首次配置

| 平台 | 下载与安装方式 |
| --- | --- |
| Windows 10 及以上（x64） | 从 Releases 下载单文件 EXE 并双击。正常启动会把程序安装到 `%APPDATA%\AutoSZUWeb\AutoSZUWeb.exe`，由该副本常驻。 |
| macOS 11 及以上（Apple 芯片和 Intel） | 将对应架构的 `.app` 放到最终目录（例如 `/Applications`），再打开应用。若 Releases 当前只有测试 DMG，可用对应架构测试包或从源码构建。测试包使用 ad-hoc 签名，首次打开可能需要在系统设置中允许。 |
| Linux / WSL | 运行核心测试与平台测试桩。 |

按程序提示打开桌面的 `userdata.txt`，第一行填写校园卡号，第二行填写统一身份认证密码。保存后再次启动，程序加密保存凭据，再移除这个明文文件。macOS 首次访问桌面时可能请求权限。

也可从终端配置并启动。Windows 先双击一次下载的 EXE，重开终端后运行下列命令。全局入口生效前，可在 PowerShell 中用 `& "$env:APPDATA\AutoSZUWeb\bin\AutoSZUWeb.exe"` 代替 `AutoSZUWeb`，在 macOS 用 `/Applications/AutoSZUWeb.app/Contents/MacOS/AutoSZUWeb` 调用。

```text
AutoSZUWeb --cli config set-credentials --account 校园卡号
AutoSZUWeb --cli resident start
AutoSZUWeb status
```

## 命令行

首次正常启动会默认为当前用户登记 `AutoSZUWeb`。Windows 从单文件 EXE 释放控制台启动器，将 `%APPDATA%\AutoSZUWeb\bin` 加入用户 Path。通过全局命令执行带参数的操作时，PowerShell 会等输出完成后再显示提示符，并通过 `$LASTEXITCODE` 返回退出码。直接运行下载的 GUI 主程序时，提示符可能提前出现。

macOS 在 `~/.local/bin` 安装命令入口并为受支持的登录 shell 配置 PATH。重开终端后即可从任意目录调用。入口异常时可通过程序完整路径运行 `--cli path status`。

Windows 和 macOS 在终端直接运行 `AutoSZUWeb` 时，程序会在后台启动并立即交还终端。首次使用时会显示配置提示。脚本需要等到常驻实例就绪时，请使用 `AutoSZUWeb --cli resident start`，也可用 `AutoSZUWeb status` 查看 `ready`。

以下命令使用 `AutoSZUWeb --cli` 前缀。常用的 `status` 也可直接写成 `AutoSZUWeb status`。

| 命令 | 用途 |
| --- | --- |
| `help`、`help config`、`version` | 查看帮助、分组用法或当前版本。 |
| `config set-credentials --account 校园卡号`、`config show` | 保存或更换凭据，查看配置状态。更换后可重启常驻进程使新凭据生效。 |
| `auth --saved`、`auth --account 校园卡号` | 使用已保存凭据或隐藏输入的密码认证一次。 |
| `resident start\|stop\|restart`、`status` | 管理常驻实例并查看本机状态。 |
| `config auto-auth on\|off` | 切换后台自动认证，常驻进程约一个监控周期内应用。手动认证仍可使用。 |
| `autostart status\|enable\|disable` | 查看或修改登录自启动。 |
| `path status\|enable\|disable` | 查看或管理全局命令入口。关闭后可从程序完整路径执行 `--cli path enable` 恢复。 |
| `network check`、`update check` | 探测外网连通性，或查询 GitHub 最新正式版本。 |
| `logs auth --tail 20`、`logs update --tail 20` | 查看日志摘要。认证日志也可以通过 `--date YYYY-MM-DD` 指定日期。 |
| `uninstall [--yes]` | 彻底卸载。非交互调用须显式传入 `--yes`。 |

脚本可在操作命令末尾加 `--json`，例如 `AutoSZUWeb --cli status --json`。退出码 `0` 表示完成，`1` 表示操作失败，`2` 表示参数或用法错误。需要在脚本中认证或配置时，使用 `--password-stdin` 从管道或重定向读取一行 UTF-8 密码。

兼容原有的 `卡号 密码`、`--auto true|false`、`--version`、`--check-update`、`--uninstall` 和 `--help`。使用 `--cli auth` 可避免把密码写入命令行历史或进程参数。

## 数据与运行机制

| 内容 | Windows | macOS |
| --- | --- | --- |
| 应用数据目录 | `%APPDATA%\AutoSZUWeb\` | `~/Library/Application Support/AutoSZUWeb/` |
| 凭据保护 | Windows DPAPI，绑定当前用户 | 登录钥匙串保存密钥，凭据使用 AES-256-GCM 加密 |
| 登录自启 | 当前用户 Run 注册表值 | 用户级 LaunchAgent |

应用数据目录包含 `setting.json`、按天写入的 `logs/auth_YYYY-MM-DD.log` 和按需写入的 `logs/update.log`。正常启用的常驻进程每轮间隔约 10 秒，在线时探测连通性，探测失败后在下一轮尝试认证。认证请求按校园网协议发送给校内服务器。

## 更新与卸载

- 每次正常进入常驻模式时，程序查询一次最新正式 Release。Windows 通过 WinHTTP 使用系统代理和 TLS 证书校验，验证 Ed25519 签名、文件大小与 SHA-256 后自动升级。新版启动验证失败时回滚。macOS 发现新版时弹窗提醒手动安装。
- Windows 从 v1.4 或更早版本升级时需要手动安装一次。遇到旧版 TLS 证书错误，或需要更换同版本的 EXE 时，先退出常驻程序，再直接覆盖 `%APPDATA%\AutoSZUWeb\AutoSZUWeb.exe`。macOS 更新时在原位置替换整个应用包。配置和密钥可继续使用。[使用指南](docs/user_manual.md#5-更新)
- 完全卸载可使用 `AutoSZUWeb --cli uninstall`，也可用 `--uninstall` 弹出确认。卸载会停止常驻实例并清理自启动、本程序登记的终端入口、配置、日志、凭据和程序本体。Windows 可能在进程退出后延迟删除程序文件。[卸载说明](docs/user_manual.md#6-卸载)

## 从源码构建与测试

项目使用 C++17、CMake 3.20 或更新版本。Windows 使用仓库提供的静态依赖和 MSYS2 MinGW UCRT64 工具链，CI 用 Ninja 构建。macOS 开发依赖通过 Homebrew 安装。

| 平台 | 命令 | 产物或用途 |
| --- | --- | --- |
| Windows | `build.bat` | 构建 `build/windows/AutoSZUWeb.exe` 并执行 CTest |
| macOS | `brew install cmake ninja curl openssl@3 nlohmann-json`，再运行 `bash build_macos.sh` | 构建并测试 `build/macos/AutoSZUWeb.app` |
| macOS 打包 | `brew install dylibbundler`，再运行 `bash package_macos.sh` | 生成包含第三方动态库的 DMG，默认输出到 `dist/macos/` |
| Linux / WSL | 安装 C++ 工具链、CMake、OpenSSL 与 nlohmann/json 开发头文件，再运行 `bash build.sh` | 在 `build/linux-test` 执行核心测试 |

可用 `ctest --test-dir <构建目录> --output-on-failure` 重跑测试。Windows 签名升级、回滚和 macOS 更新提醒的验证方法见 [架构文档的测试体系](docs/Architecture_and_API.md#9-测试体系)。

## 正式发布

版本号以 [CMakeLists.txt](CMakeLists.txt) 的 `project(... VERSION ...)` 为准。正式发布使用匹配的 `vX.Y.Z` 标签，标签工作流构建和验证 Windows x64、macOS arm64 与 x86_64。工作流使用草稿 Release 上传和核对资产，再公开发布。自动发布前预建 Release 时，请保持草稿状态。[发布工作流](.github/workflows/build.yml)

| GitHub Actions 配置 | 内容 |
| --- | --- |
| Variables | `AUTOSZUWEB_UPDATE_KEY` 为 32 字节 Ed25519 公钥的 64 位十六进制字符串。macOS 正式签名还需要 `MACOS_SIGN_IDENTITY` 和 `APPLE_TEAM_ID`。 |
| Secrets | `AUTOSZUWEB_UPDATE_PRIVATE_KEY` 为对应的 Ed25519 私钥 PEM。macOS 分发需要 `MACOS_CERTIFICATE_P12`（Base64）、`MACOS_CERTIFICATE_PASSWORD`、`APPLE_ID` 和 `APPLE_APP_SPECIFIC_PASSWORD`。 |

Windows 发布资产包括单文件 EXE、`update-manifest.json` 和 `update-manifest.sig`。正式 macOS DMG 需要 Developer ID Application 签名及 Apple 公证。凭据缺失时，工作流仍可独立发布 Windows，macOS ad-hoc 包按测试产物处理。

初次配置发布时，在受保护的环境使用 `openssl genpkey -algorithm Ed25519 -out release.pem` 生成私钥。可在 Bash 中使用 `openssl pkey -in release.pem -pubout -outform DER | tail -c 32 | xxd -p -c 32` 读取公钥。后续发布应沿用客户端内嵌公钥对应的私钥，更换公钥需要用户手动安装新版本。私钥和公证凭据由 GitHub Actions Secrets 管理。

## 文档

- [使用指南](docs/user_manual.md)
- [架构及 API 说明](docs/Architecture_and_API.md)
- [仓库开发规范](AGENTS.md)
- [MIT 许可证](LICENSE)
