# F01 构建系统与依赖管理

**状态**：已完成（MSBuild 外壳待验证） · 对应清单：[todolist](../planning/todolist.md#f01-构建系统与依赖管理-x)

## 目标

一条命令同时产出原生静态库、测试与 WinUI 外壳，且产物路径对 `.vcxproj` 稳定可依赖。

## 目标划分

| CMake 目标 | 类型 | 内容 | 依赖 |
| --- | --- | --- | --- |
| `spot_core` | STATIC | C17 核心 | libc、kernel32、yyjson（私有） |
| `spot_core_cpp` | INTERFACE | `interop.hpp` 头文件库 | `spot_core` |
| `spot_platform` | STATIC | 路径/UTF/日志/Shell | `spot_core`、spdlog、shell32、ole32 |
| `spot_services` | STATIC | SearchCoordinator、ConfigurationManager | `spot_core_cpp`、`spot_platform` |
| `spot_ui` | STATIC | Strings、LauncherViewModel | `spot_services` |
| `spot_tests_core` / `spot_tests_services` | EXE | GoogleTest | 上述 + `GTest::gtest_main` |

WinUI 外壳不进 CMake：`apps/launcher/SpotSearching.vcxproj` 直接链接上述 `.lib`。

## IDE 索引（CLion）

WinUI 外壳由 MSBuild 构建，CMake 侧看不到它，CLion 会把这些文件当成"无归属文件"。
为此 `apps/CMakeLists.txt` 注册了一个**纯索引目标** `spot_shell_ide`：

- `add_library(... OBJECT EXCLUDE_FROM_ALL)`：`cmake --build`（含 `build.ps1`、CI）永不编译它；
- 源文件**不再**标记 `HEADER_FILE_ONLY`：否则 CLion 拿不到编译参数，会满屏
  `Cannot find file 'vector'`、`Cannot find directory 'spot' / 'winrt'` 之类的告警；
  现在它有一份与 `.vcxproj` 对齐的编译命令（宏、include、`/utf-8`），索引与补全按 MSVC 语义工作；
- 只有布局/资源/工程文件（`.xaml`、`.resw`、`.manifest`、`.vcxproj`）仍是 `HEADER_FILE_ONLY`。

另外各库通过 `target_sources(... PUBLIC ...)` 登记公开头文件，解决"未被任何 .cpp 引用的接口头"
（如 `plugin_host.h`）同样不属于任何 target 的问题。

索引路径（均按存在性自动挂载）：

| 路径 | 覆盖范围 | 来源 |
| --- | --- | --- |
| `apps/launcher/obj/x64/<cfg>/Generated Files` | `winrt/Windows.*` 与 `winrt/Microsoft.UI.*` | cppwinrt 生成物（需跑过一次 MSBuild） |
| `…\Windows Kits\10\Include\<ver>\cppwinrt` | `winrt/Windows.*` | Windows SDK；**仅在上一条缺失时兜底** |
| `%USERPROFILE%\.nuget\packages\microsoft.windowsappsdk\*\include` | WinUI interop 头 | NuGet |
| `out/vcpkg_installed/x64-windows/include` | spdlog / yyjson / sqlite3 | vcpkg |

两条 `winrt` 路径不能同时使用：SDK 与 cppwinrt 生成物的 `base.h` 版本不同，混用会触发
`Mismatched C++/WinRT headers` 的 static_assert，所以生成目录优先、存在时不再挂 SDK 路径。

首次使用：先跑一次 `scripts/build.ps1 -Config Debug` 生成投影，再在 CLion 里
**Reload CMake Project**，告警才会全部消失。

## CLion 配置

CLion 可能同时存在两个 CMake profile，务必使用 **Visual Studio 工具链** 的那个（或直接启用
`CMakePresets.json` 里的 `debug`）：

| profile | 结果 |
| --- | --- |
| Visual Studio + vcpkg | ✅ 配置成功，符号可解析 |
| 自带 MinGW | ❌ `yyjson_DIR-NOTFOUND`，配置失败后全项目显示 "Cannot resolve symbol" |

MinGW profile 失败是预期行为：本项目依赖 vcpkg 的 `x64-windows` 三元组（MSVC 产物），
且技术决策指定 MSVC 作为主编译器。切换方式：`Settings → Build, Execution, Deployment → CMake`，
把 profile 的 Toolchain 改为 Visual Studio，或删除该 profile。

## 检查与 CI

| 入口 | 内容 |
| --- | --- |
| `scripts/check.ps1` | 编译（`/W4` + `/WX`）+ clang-format 检查；`-Tidy` 追加 clang-tidy |
| `.clang-format` | 风格唯一来源（clang-format 18.1.8） |
| `.clang-tidy` | 静态检查规则集 |
| `.editorconfig` | 缩进/字符集/换行；`.ps1` 强制 UTF-8 BOM |
| `.github/workflows/ci.yml` | `format` job（ubuntu，格式检查）+ `windows` job（构建 + CTest） |

CI 的 windows job 调用 `build.ps1 -WarningsAsErrors`，即 `SPOT_WARNINGS_AS_ERRORS=ON`；
本地默认关闭该选项，避免第三方头文件告警阻断日常开发。

## build.ps1 流程

1. `vswhere` 定位含 `VC.Tools.x86.x64` 的 VS 安装
2. `Launch-VsDevShell.ps1 -Arch amd64 -HostArch amd64` 激活 MSVC（不经过 `cmd.exe`）；
   调用前把 `[Console]::OutputEncoding` 临时切成 UTF-8，失败时回退到 `vcvars64.bat` 导入环境
   （原因见“已知问题”里的 GBK 解码问题）
3. 把 VS 自带 Ninja 目录加入 `PATH`
4. 若 `.vcpkg/` 缺失 → `git clone --depth 1`；检查 `vcpkg.json` 固定 baseline 的
   `versions/baseline.json` 是否可读，缺失时 `git fetch --depth 1 origin <baseline>`；
   最后在 `vcpkg.exe` 缺失时运行 `bootstrap-vcpkg.bat`
5. `cmake --preset <preset>`（触发 vcpkg manifest 安装到 `out/vcpkg_installed`）
6. `cmake --build --preset <preset>`
7. 停止可执行路径与当前配置输出 `apps/launcher/x64/<Configuration>/SpotSearching.exe` 相同的运行实例，
   最多等待 5 秒释放文件锁；其他配置、其他检出目录和安装目录的实例不受影响
8. `msbuild apps\launcher\SpotSearching.vcxproj /restore /p:Configuration=... /p:Platform=x64`

`-SkipUi` 只跑 5–6，不停止运行实例；`-SkipNative` 只跑 7–8，`-Clean` 删除 `out/build`。
`run.ps1` 的正常构建启动流程也会先停止同一路径的旧实例，再启动新产物。

## 路径契约（改一处必须改两处）

| 产物 | 路径 | 消费方 |
| --- | --- | --- |
| 原生静态库 | `out/build/<preset>/lib/*.lib` | `.vcxproj` 的 `SpotNativeLibDir` |
| vcpkg 头文件/库 | `out/vcpkg_installed/x64-windows/{include,lib}` | `.vcxproj` 的 `SpotVcpkgInstalled` |
| 可执行文件 | `apps/launcher/x64/<Configuration>/SpotSearching.exe` | 手工运行 / 后续打包 |

preset 名：`debug` / `release` / `relwithdebinfo`（与 `.vcxproj` 的 `SpotPresetName` 映射一致）。

## 依赖管理

- `vcpkg.json` 固定 `builtin-baseline`（当前 `20cea6e1…`），依赖：yyjson、spdlog、sqlite3、gtest。
- 新增依赖：改 `vcpkg.json` → 重新 configure（manifest 会自动同步）→ 更新本表与 `AGENTS.md`。
- sqlite3 带 `fts5` 特性（L2 索引需要），由 `spot_core` 私有链接。

## 前置条件

| 组件 | 是否必需 | 说明 |
| --- | --- | --- |
| VS 2022/2026 Build Tools + 「使用 C++ 的桌面开发」 | 必需 | MSVC、Windows SDK、CMake、Ninja |
| 「Windows 应用程序开发」工作负载 | 不需要 | 外壳使用运行时 XAML，不触发 XAML 代码生成 |
| CMake ≥ 3.28 | 必需 | 已用 4.4 验证 |
| git | 首次 bootstrap vcpkg | 之后可离线 configure（依赖已缓存） |

## 运行时 XAML 方案

外壳不再是「XAML 编译 + `.g.h` 代码隐藏」模型，而是：

1. `.xaml` 作为普通布局源放在 `apps/launcher/xaml/`，`SpotSearching.vcxproj` 里登记为 `None`
   （不是 `Page`/`ApplicationDefinition`），构建后由 `CopyXamlLayout` 目标复制到 `$(OutDir)xaml\`；
2. `main.cpp` 提供 `wWinMain`：`init_apartment(single_threaded)` → `Application::Start`；
3. `App` 继承 `ApplicationT<App, IXamlMetadataProvider>`，并把三个方法委托给
   `XamlControlsXamlMetaDataProvider`；【必须】否则 WinUI 解析不到自身控件类型与主题资源，
   `XamlControlsResources` 会抛
   `Cannot find a resource with the given key: AcrylicBackgroundFillColorDefaultBrush`；
4. 主题字典在 `OnLaunched` 里合并进 `Application.Resources`：构造期给 `Resources` 赋值会抛
   `E_UNEXPECTED`（0x8000FFFF）；
5. 窗口用 `XamlReader::Load` 解析布局，`FindName` 取控件，事件在构造函数里用 C++ 绑定；
6. `App.xaml` 已删除：应用级资源就是 `XamlControlsResources`，在 `App::OnLaunched` 中合并。

代价与约束：

- 布局无编译期检查：`x:Name` 写错会在启动时抛 `hresult_error` 并被 `App::OnLaunched` 记入日志，
  同时把原因追加到 `%TEMP%\SpotSearching.startup.log`（日志系统未就绪时的唯一线索）；
- `.xaml` 里不能写 `x:Class` 与事件属性（没有代码隐藏类可绑定）；
- 修改布局后无需重编译，重新运行即可生效（复制的文件按 `SkipUnchangedFiles` 增量更新）。

## 外壳工程的三个硬约束（实测得到）

| 约束 | 不遵守的后果 |
| --- | --- |
| 不启用预编译头（`PrecompiledHeader=NotUsing`，公共前置头是 `shell_common.h`） | WinUI 投影让 PCH 涨到 ~1 GB；MSBuild 下 pch.cpp 与普通编译单元宏表不一致会触发 C1853，现象是 cl 长时间无输出、CPU 接近 0（看起来像死锁） |
| Debug 链接 vcpkg 的 `debug\lib`（`spdlogd.lib`/`fmtd.lib`），并复制 `debug\bin` 的 DLL | 混用 Release 版 vcpkg 库会同时存在 `/MD` 与 `/MDd` 两套 CRT 堆，启动期 `InitLogging` 报 `0xC0000374` 堆损坏 |
| 构建后把 vcpkg 运行库 DLL 复制到 exe 同目录（`CopyRuntimeDlls` 目标） | 启动直接弹「找不到 yyjson.dll」 |
| PRI 文件名必须是 `resources.pri`（`.vcxproj` 里 `ProjectPriFileName`） | 非打包应用的 MRT 只加载 `resources.pri`；默认的 `$(TargetName).pri` 会被忽略，`ResourceLoader` 全部回退成 key |

另外 `DebugInformationFormat` 固定为 `ProgramDatabase`（`/Zi`）：`/ZI`（Edit and Continue）
配合 WinUI 头文件会显著拖慢编译。

## 已知问题

- 中文 MSVC 的 `/showIncludes` 若被 CMake 按错误代码页解码，Ninja 会漏记头文件依赖，
  增量构建可能混入旧类布局并在运行时报堆损坏。顶层 CMake 用 `ENCODING NONE` 重新探测
  原始前缀，按编译器实际输出写入 Ninja；已有错误依赖库需完整重编译一次恢复。
- 浅克隆的最新提交可能不含 manifest 固定的历史 baseline；仅有 `vcpkg.exe` 也不代表版本信息完整。
  `build.ps1` 在每次原生构建前检查 baseline 对象，按需补取；已具备该对象时不访问网络。
- 运行中的 exe 不能被链接器覆盖，会报 `LNK1168`（错误代码 32）；只关闭设置窗口会保留托盘进程。
  `build.ps1` 已在外壳构建前按完整路径停止目标实例；直接调用 MSBuild 时，需要先从托盘退出应用。
- NuGet 的 C++ 还原固定写入 `native,Version=v0.0` 资产框架，因此项目**不能**设置
  `ApplicationType=Windows Store`（那会让构建要求 `UAP,Version=v10.0` 资产，与 Build Tools 冲突）；
  这也正是采用运行时 XAML 的直接原因。
- 非打包应用的 MRT 只认 exe 同目录的 `resources.pri`。若目录里残留旧的 `resources.pri`，
  即使重新生成了 `SpotSearching.pri` 也不会生效（表现为新加的 resw 键全部显示成 key 本身）。
- `.vcxproj` 依赖 NuGet 拉取 `Microsoft.WindowsAppSDK` / `CppWinRT` / `SDK.BuildTools`，离线环境会失败。
- 首次 configure 会下载并编译 vcpkg 依赖；本机实测约 2.5 分钟，之后增量不足 1 秒。
- 无预编译头时单个编译单元约 20–30 秒（WinUI 投影很大），外壳全量重建约 3 分钟。
- Release 下 vcpkg 为动态 CRT，打包时必须带上 `spdlog`/`sqlite3`/`yyjson` 的 DLL（F28）。
- **Windows PowerShell 5.1 + 中文系统（代码页 936）下 `Launch-VsDevShell.ps1` 会失败**：
  它把 VS 安装清单（UTF-8 JSON）按 GBK 解码，中文描述里的破折号（`—`，UTF-8 `E2 80 94`）
  会把后面的引号一起吃掉，报 `ConvertFrom-Json : 传入的对象无效，应为":"或"}"`。
  `build.ps1` 现在在调用前临时设置 `[Console]::OutputEncoding = UTF8`，并在失败时改用
  `chcp 65001 && vcvars64.bat && set` 导入环境；PowerShell 7 默认 UTF-8，不受影响。
