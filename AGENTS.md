# AutoSZUWeb 开发规范

本文件适用于整个仓库。AutoSZUWeb 是深圳大学校园网自动认证客户端。Windows 发布单文件 EXE，macOS 发布 `.app` 和 DMG，Linux/WSL 用于运行测试。

## 分支与提交

- 用户未明确要求新建分支时，默认在 `main` 分支修改和提交。用户指定分支时，按其要求操作。

## 代码组织与风格

- 使用 C++17、CMake 3.20 或更新版本。macOS 的 Cocoa UI 使用 Objective-C++。沿用所改文件的命名、四空格缩进和大括号风格，避免顺手重排无关代码。
- 共享接口放在 `include/`，实现放在 `src/`，跨模块复用的私有实现可放在 `src/internal/`。Windows、macOS 和 Linux 测试桩分别放在 `src/windows/`、`src/macos/` 和 `src/linux/`。macOS 与 Linux 共用的套接字和单实例代码放在 `src/posix/`。
- 新增源文件时在 [CMakeLists.txt](CMakeLists.txt) 登记到对应目标。可独立测试的配置、CLI 解析、监控逻辑和清单校验放在 `AutoSZUWebCore`。程序入口、认证协议和更新编排归 `AutoSZUWeb` 应用目标，平台实现由 CMake 按目标选入。
- 路径沿用 `file_path.h` 的接口和 `std::filesystem::path`，弹窗沿用 `AppUI`，系统接口按平台实现。传给 Windows 系统 API 的文本在平台边界转换为 UTF-16。用户可见提示沿用项目现有的中文和 UTF-8 文本。

## 运行行为与兼容性

- 在 `src/cli.cpp` 解析参数，在 `src/AutoSZUWeb.cpp` 分派执行。保留手动认证一次后退出、无配置写入的行为。常驻模式由 `Runtime::SingleInstanceGuard` 防止重复运行。
- 网络监控沿用 `Runtime::MonitorCallbacks`。在线时探测连通性，探测失败后在下一轮尝试认证。认证先走教学区 SRun，失败后再走宿舍区 ePortal，通过 `WriteAuthLog` 统一记录结果。
- 修改配置时保留 `setting.json` 的其他字段。`AutoAuth` 缺失时默认开启，常驻进程运行期间读取开关变化。保留 Windows 从 `autoWEB.json` 迁移的路径。Windows 使用 DPAPI，macOS 使用钥匙串与 AES-256-GCM。首次配置成功保存密文后再删除明文 `userdata.txt`，日志和测试材料中避免使用真实账号、密码或密钥。

## 更新与发布

- 自动检查只在每次正常进入常驻模式时查询一次 GitHub 最新正式 Release，独立于 `AutoAuth`。避免在认证循环、更新辅助进程或 Windows 试运行中重复查询。`--check-update` 是显式诊断命令，仅查询版本。
- Windows 交接安装前必须校验 Ed25519 清单签名、版本、平台、包名、文件大小和 SHA-256。保留同卷替换、试运行确认、失败回滚和中断恢复。同一失败版本应跳过自动重装。macOS 发现新版时由独立进程弹窗提示前往 GitHub Releases 手动更新，常驻进程继续执行网络监控。
- 版本号以 `CMakeLists.txt` 中的 `project(... VERSION ...)` 为准。正式标签使用与之匹配的 `vX.Y.Z`。变更更新清单、资产命名或校验逻辑时，同步核对 [packaging/release.py](packaging/release.py) 和客户端的清单解析。
- 正式 Windows 发布使用 `AUTOSZUWEB_UPDATE_KEY` 与匹配的 `AUTOSZUWEB_UPDATE_PRIVATE_KEY`。私钥和公证凭据存放在 GitHub Actions Secrets。正式 macOS DMG 需要 Developer ID Application 签名及 Apple 公证。凭据缺失时，ad-hoc 包仅作为 Actions 测试产物，Windows 仍可独立发布。标签工作流会在校验资产后自动公开 Release，日常验证使用分支或 PR。 [发布配置](README.md#正式发布) · [实际工作流](.github/workflows/build.yml)

## 构建与验证

| 环境 | 仓库提供的验证入口 |
| --- | --- |
| Windows | 在 MSYS2 MinGW UCRT64 工具链可用的环境下，从仓库根目录运行 `build.bat`。CI 使用 UCRT64 与 Ninja。 |
| macOS | 运行 `bash build_macos.sh`，用 `bash package_macos.sh` 验证 DMG 打包。CI 覆盖 arm64 和 x86_64。 |
| Linux / WSL | 运行 `bash build.sh` 构建并验证平台桩。 |

- 已构建的目录可用 `ctest --test-dir <构建目录> --output-on-failure` 重跑。共享逻辑测试位于 `tests/test_main.cpp`，Cocoa UI 测试位于 `tests/mac_ui_test.mm`。
- 更新改动按 CI 的环境设置执行 `tests/upgrade_windows.ps1` 或 `tests/upgrade_macos.py`。Windows 脚本使用临时签名密钥和本地 Release 夹具验证升级、回滚与中断恢复。macOS 脚本使用独立测试钥匙串和本地 Release 夹具验证启动检查次数与弹窗。
- 测试数据和桌面路径用 `AUTOSZUWEB_DATA_ROOT`、`AUTOSZUWEB_DESKTOP_ROOT` 指向临时目录。macOS 另用 `AUTOSZUWEB_LAUNCH_AGENT_DIR` 重定向 LaunchAgent，并使用独立测试钥匙串与 service 名。测试完整卸载时使用独立系统账户或测试机，路径覆盖无法隔离所有注册表或 `launchctl` 操作。
- 只提交源码、测试夹具、资源和所需文档，避免带入 `build/`、`dist/`、临时用户配置或签名材料。变更用户可见行为时更新 [README](README.md) 和 [使用指南](docs/user_manual.md) 的相关部分，变更模块边界或接口时更新 [架构与 API 说明](docs/Architecture_and_API.md)。
