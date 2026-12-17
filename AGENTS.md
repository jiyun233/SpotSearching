# AGENTS.md

本文件面向在本仓库内工作的 AI 代理与人类协作者。它只说明「现状、约定、怎么改」；
所有硬性约束在 [docs/architecture/boundaries.md](docs/architecture/boundaries.md) 中定义，
两者冲突时以边界文档为准。

**文档导航**

| 文档 | 用途 |
| --- | --- |
| [README.md](README.md) | 项目介绍、快速开始、技术栈 |
| [docs/planning/todolist.md](docs/planning/todolist.md) | 全部功能条目与勾选状态（唯一明细来源） |
| [docs/planning/progress.md](docs/planning/progress.md) | 进度统计、验证状态、风险 |
| [docs/features/](docs/features/) | 每个功能的实现细节 |
| [docs/architecture/boundaries.md](docs/architecture/boundaries.md) | 硬性实现边界 |

---

## 1. 项目定位

Windows 桌面搜索启动器（类 macOS Spotlight），渐进式搜索 + 应用/文件搜索 + 可选 AI 与插件。

- 核心搜索逻辑：C17，无 C++ 运行时依赖
- 平台与 UI：C++20 + WinUI 3 + C++/WinRT + XAML
- 部署：Unpackaged（无 MSIX 标识）
- 架构：分层模块化单体，C ABI 作为核心边界
- 硬性前提：普通搜索永远不依赖网络、AI、插件

---

## 2. 已确认的技术决策

下表是**已经拍板**的内容，改动需要先改本节与边界文档，再改代码。

| 领域 | 决策 | 落地位置 |
| --- | --- | --- |
| 最低系统版本 | Windows 10 1809（17763） | `apps/launcher/SpotSearching.vcxproj`、CMake target 版本 |
| 核心语言 | C17 | `core/` |
| UI 语言 | C++20 | `platform/`、`services/`、`ui/`、`apps/` |
| UI 框架 | WinUI 3 + C++/WinRT + XAML | `apps/launcher/` |
| XAML 装配 | **运行时 XAML**：`.xaml` 不参与 XAML 编译，启动时 `XamlReader::Load` 载入，事件与 `x:Name` 在 C++ 侧绑定 | `apps/launcher/xaml/`、`xaml_loader.h` |
| 进程模型 | 单进程 + Launcher / Manager 两个窗口，一个 exe | `AppServices`、`LauncherWindow`、`ManagerWindow` |
| WinUI 项目切分 | 单个 exe 项目承载全部 XAML | `apps/launcher/SpotSearching.vcxproj` |
| 部署模式 | Unpackaged + `WindowsAppSDKSelfContained` | `.vcxproj` 的 `WindowsPackageType=None` |
| 构建 | CMake(Ninja+MSVC) 编原生库；MSBuild 编 XAML 外壳；PowerShell 编排 | `CMakePresets.json`、`scripts/build.ps1` |
| 依赖管理 | vcpkg manifest，仓库内 `.vcpkg/`，安装到 `out/vcpkg_installed/` | `vcpkg.json`、`CMakePresets.json` |
| 测试 | CTest + GoogleTest | `tests/` |
| 搜索与图标调度 | 搜索池固定 2 worker/队列 64，待执行查询只保留最新一次；拒绝提交时不在 UI 内联搜索；Shell 图标独立 2 worker，最多 2 个加载/回填任务 | `SearchCoordinator`、`apps/launcher/icon_provider` |
| JSON | yyjson（core / services 私有依赖） | `core/src/config/config.c`、`services/src/openai_provider.cpp` |
| 日志 | spdlog，只在 platform 层引用；core 通过 sink 回调 | `platform/windows/src/logging.cpp` |
| 搜索引擎 | 应用 L1 + 专用内存文件名索引（Unicode 字符候选过滤、前缀快速通道、Top-K）+ SQLite 持久化；FTS5 不作为模糊匹配的必经筛选 | `core/src/search/`、`core/src/index/`、P5 |
| 数据库并发 | WAL + 单写线程 + 每线程读连接 | 待 P5 实现，接口见边界文档 |
| 文件索引 | 自建 NTFS MFT + USN 增量索引；无卷权限或非 NTFS 时目录扫描 + 变化通知；Windows Search 为后续可选补充 | P5、`docs/features/18-native-file-search.md` |
| 索引权限 | UI 保持普通权限；当前进程具有卷权限时启用 NTFS 快速通道，否则降级。独立特权索引服务列为独立交付模块，落地前不声称普通权限可读取 MFT | P5、P14 |
| AI | 可插拔 Provider；llama.cpp 以**独立子进程 sidecar** 运行；默认关闭；sidecar 协议为 HTTP/1.1 + OpenAI 兼容端点（仅回环），云端与本地共用同一 Provider 实现 | `services/ai_provider.h`、`services/openai_provider.h`、`services/llama_sidecar.h` |
| 插件 | 独立 C ABI，`kPluginAbiVersion = 1` | `services/plugin_host.h` |
| i18n | `.resw` + `ResourceLoader`；core 只返回错误码 | `apps/launcher/Strings/`、`ui/strings.h` |
| 许可证 | Apache-2.0 | `LICENSE` |
| 工具链 | VS 2026 Build Tools（MSVC 14.52）+ Windows SDK 10.0.26100 + CMake 4.4 + Ninja | `scripts/build.ps1` |
| 代码质量门禁 | `/W4` + 警告即错误（CI）、clang-format 18.1.8、clang-tidy、GitHub Actions | `.clang-format`、`.clang-tidy`、`scripts/check.ps1`、`.github/workflows/ci.yml` |
| 命名 | 产品 `SpotSearching`，exe `SpotSearching.exe`，C ABI 前缀 `spot_`，C++ 命名空间 `spot::` | 全仓库 |

---

## 3. 目录地图

```text
core/                    C17 核心（静态库 spot_core）
  include/spot/common/   spot_str、错误码、UTF-8、日志接口
  include/spot/search/   matcher / scorer / result / engine
  include/spot/cache/    L0 查询缓存
  include/spot/index/    L2 SQLite + FTS5 索引
  include/spot/scheduler/线程池与取消源
  include/spot/config/   配置模型（JSON 持久化）
  cpp/include/spot/core/interop.hpp   C++ RAII 封装（header-only，spot_core_cpp）

platform/windows/        C++20 平台层（spot_platform）：路径、UTF 转换、日志、Shell 打开
services/                C++20 应用服务（spot_services）：SearchCoordinator、ConfigurationManager、
                         AI/索引/插件接口
ui/                      与 WinUI 无关的 UI 逻辑（spot_ui）：Strings、LauncherViewModel
plugins/                 插件 SDK 头文件（C ABI v1）与 hello-source 示例插件
  sdk/include/spot/plugin/plugin_api.h   纯 C 插件接口与能力位
  worker/plugin_worker_main.cpp          独立插件工作进程（一插件一进程，管道帧协议）
  examples/hello-source/                 最小 SearchSource 示例插件（CMake 构建）
  examples/demo-calculator/              演示计算器插件（= / calc 触发，CMake 构建）
apps/launcher/           WinUI 3 外壳（MSBuild）：main.cpp / App / 两个窗口 / xaml_loader
  xaml/                  运行时载入的布局（不参与 XAML 编译，构建后复制到输出目录）
  Strings/               en-US / zh-CN 的 .resw
tests/                   GoogleTest 用例（core / services / ui 三组）
scripts/                 build.ps1、run.ps1、test.ps1、check.ps1、package.ps1、sync.ps1
installer/               Inno Setup 安装包脚本（由 package.ps1 调用）
.idea/runConfigurations/ CLion 运行按钮（其余 .idea 状态不入库）
docs/planning/           todolist.md（功能清单）、progress.md（进度与验证）
docs/features/           每个功能的实现细节
docs/architecture/       boundaries.md（技术实现边界）
LICENSE                  Apache-2.0
```

**与原始规划的偏差（有意为之，勿"修正"）：**
`ui/` 只放非 XAML 逻辑；XAML 全部位于 `apps/launcher/xaml/`。
原因：运行时载入的布局需要与 exe 的相对路径固定（构建后复制到 `xaml\`），放别处会打乱部署。
`apps/` 下没有 `manager/` 独立工程，因为已确认单进程双窗口、单 exe。

---

## 4. 构建与测试

前置条件（缺一不可）：

1. Visual Studio 2022/2026 Build Tools，勾选「使用 C++ 的桌面开发」（含 MSVC、Windows SDK、CMake/Vcpkg 组件）
2. CMake ≥ 3.28
3. git（用于 bootstrap vcpkg）

WinUI 3 外壳使用运行时 XAML，不需要「Windows 应用程序开发」工作负载，Build Tools 即可构建。

```powershell
./scripts/build.ps1 -Config Debug          # CMake 原生库 + MSBuild WinUI 外壳
./scripts/build.ps1 -Config Release
./scripts/build.ps1 -Config Debug -SkipUi  # 只构建原生库与测试
./scripts/run.ps1                          # 构建并启动 exe（-NoBuild 跳过构建）
./scripts/test.ps1                         # 构建 Debug 并跑 ctest
./scripts/check.ps1                        # 编译检查（警告即错误）+ 格式检查；-Tidy 追加 clang-tidy
./scripts/package.ps1 -Config Release      # 便携 zip + Inno Setup 安装包 + latest.json + SHA256SUMS.txt
```

CLion 运行按钮（`.idea/runConfigurations/`，可提交入库）：

| 按钮 | 实际命令 |
| --- | --- |
| `Run SpotSearching` | `scripts/run.ps1 -Config Debug` |
| `Build Native (Debug)` | `scripts/build.ps1 -Config Debug` |
| `Test All` | `scripts/test.ps1` |

脚本编码：所有 `.ps1` 必须保存为 **UTF-8 with BOM**，否则 Windows PowerShell 5.1 会按 ANSI 解析中文导致语法错误。

脚本会自动 bootstrap `.vcpkg/`、通过 `vcvars64.bat` 激活 MSVC 环境、补上 VS 自带 Ninja 的 PATH。

产物路径契约（`.vcxproj` 依赖，不要改）：

- 原生静态库：`out/build/<preset>/lib/*.lib`，preset 为 `debug` / `release` / `relwithdebinfo`
- vcpkg 依赖：`out/vcpkg_installed/x64-windows/{include,lib}`
- WinUI 可执行文件：`apps/launcher/x64/<Configuration>/SpotSearching.exe`

---

## 5. 代码规则

### C17 核心（`core/`）

- 只依赖 libc + 少量 Win32 基础原语（`kernel32` 的线程/同步、`MultiByteToWideChar`）。
- 禁止：C++ 头文件、COM/WinRT、WinUI、spdlog、任何 UI 概念。
- 对外函数返回 `spot_status`；不抛异常；不带本地化文案。
- 字符串统一 UTF-8 + `spot_str`（不拥有所有权、不保证 `'\0'` 结尾）。
- 结构体零初始化用 `= {0}`；不使用可变长数组；不使用 POSIX 函数。
- 新增 API 必须同时更新 `core/cpp/include/spot/core/interop.hpp` 的 RAII 封装。

### C++20 层（`platform/`、`services/`、`ui/`、`apps/`）

- 错误码跨层传递，不用异常表达业务失败；异常只允许出现在 WinUI/WinRT 边界并就地捕获。
- 不跨 C ABI 传 STL 容器、智能指针或异常。
- 头文件用 `#pragma once`（platform/services/ui）或 include guard（core 对外 C 头）。
- 命名：类型 `PascalCase`，函数/变量 `camelCase`，成员变量尾下划线，常量 `kPascalCase`。
- 依赖注入优先：`SearchCoordinator` 不自己创建引擎/线程池。

### 语法与风格（强制）

- **优先使用语言现有的高级特性，写出尽量精简的表达**，不要沿用 C89 式的冗长写法：
  - C17：`static_assert`、指定初始化器、`stdbool.h`/`stdint.h`、复合字面量、`inline`、
    `_Generic` 做类型分派；不要用宏替代类型安全的常量。
  - C++20：`std::string_view`、`constexpr`、`[[nodiscard]]`、`std::span`、`if constexpr`、
    结构化绑定、`std::bit_cast`、范围 for；不要裸 `new/delete`，不要手工管理 C 字符串。
- 精简不等于炫技：一处写法如果让审查者要停顿才能读懂，就换成直白版本。
- 语言版本已是上限（C17 / C++20），不要为了"更新"使用未确定的 C23 特性；升级需要先改本节决策。
- 格式由 `.clang-format`（clang-format 18.1.8）唯一决定，提交前必须通过 `scripts/check.ps1`；
  不要手工对齐或用 IDE 私有格式覆盖。
- 静态检查配置在 `.clang-tidy`；新增告警要么修复，要么在该文件里显式豁免并注明原因。
- 禁止用 `#pragma warning(disable)` 静默警告；确需抑制时在评审说明并在最近位置注释。

### 日志

统一用 `core/include/spot/common/log.h` 的 `SPOT_LOG_*` 宏（C 与 C++ 都用）。
不要在业务代码里直接 `#include <spdlog/...>`，只有 `platform/windows/src/logging.cpp` 可以。

### 测试

- 新增 C 核心行为 → 在 `tests/core/` 加 GoogleTest 用例，断言行为而非具体分数（除非是契约）。
- 排序、去重、取消、错误码必须有测试。
- 测试不得依赖真实用户目录；用相对路径或临时文件并在 `TearDown` 清理。

---

## 6. 常见改动指引

**新增配置字段**

1. `core/include/spot/config/config.h` 的 `spot_config` 加字段（定长数组或所有者指针）
2. `core/src/config/config.c`：默认值 + `spot_config_load_json` + `spot_config_save_json`（含越界钳制）
3. `tests/core/test_config.cpp` 补 round-trip 用例

**新增 UI 文案**

1. `apps/launcher/Strings/en-US/Resources.resw` 与 `zh-CN/Resources.resw` 同时加 key
2. 代码里通过 `AppServices::Instance().strings().Get(L"Key")` 或 `Format(L"Key", {arg})`
3. 禁止在 .cpp/.xaml 里写字面量句子

**新增搜索源（L3）**

实现 `spot::services::DeepSearchSource`，在 `SearchCoordinator` 的 L3 阶段接入；
不要直接访问 `Engine`/`QueryCache` 的内部状态，也不要在 UI 线程调用。

**新增 C 核心能力**

`core/include/...` 头文件 → `core/src/...` 实现 → `interop.hpp` 封装 → `tests/core/` 用例 →
如涉及线程，确认取消语义与内存所有权。

**新增第三方依赖**

改 `vcpkg.json`，并在首次 bootstrap 后跑 `vcpkg x-update-baseline` 写入 `builtin-baseline`
以固定版本（当前 manifest 未固定，属于已知缺口）。

---

## 7. 禁止事项

- 引入 C# / .NET 运行时 / Qt / Electron / 任何脚本运行时作为业务宿主
- 在 core 中 `#include` C++ 标准库、WinRT、WinUI、日志库
- 跨 ABI 传递 STL 容器、C++ 对象指针、异常
- 在业务模块里自行拼接用户目录路径（统一走 `platform::AppPaths`）
- 把 AI、网络请求、文件扫描放进启动或普通搜索的同步路径
- 在启动阶段加载模型或全盘扫描
- 为「将来可能用到」而增加抽象层、兼容 shim 或未使用参数

---

## 8. 当前状态与已知缺口

已实现并**在 MSVC 下实际编译、测试通过**（MSVC 19.52 / Ninja，零警告，CTest 108/108，Debug + Release）：

- L1 匹配（exact / prefix / word-prefix / acronym / substring / fuzzy，UTF-8 码点安全）
- 评分（匹配、新鲜度、频次、来源、固定项）与稳定排序、去重
- L1 内存引擎、L0 查询缓存（LRU + 剪枝）
- L2 SQLite + FTS5 索引（schema v1、WAL、单写连接 + 读连接池、批量事务、前缀检索、可取消）
- 原生文件名内存快照：Unicode 字符候选过滤、前缀快速通道、ASCII 优化、Top-K、多词 AND、SQLite 快照缓存；
  独立后台目录采集/变化通知已验证，NTFS MFT/USN 代码已编译，特权卷实测和独立服务待完成
- 线程池（固定大小、有界队列、取消源）
- JSON 配置读写（yyjson），配置往返与损坏文件处理有测试
- `SearchCoordinator`（Query ID 隔离、L0→L1→L2 渐进批次、待执行查询合并、退出等待回调）
- `LauncherViewModel`（批次合并、排序、选中项钳制）、`Strings`（占位符格式化）
- 应用发现覆盖开始菜单 `.lnk`、App Paths 与 `shell:AppsFolder`。独立后台线程监听开始菜单、定期核对应用目录并更新 L1 与 L2，应用搜索结果可直接启动
- 分类 Grid 展示应用、文件、文件夹与其他结果，图标下显示名称；请求 64×64 Shell 图标（独立后台池提取像素，UI 线程位图缓存最多 256 项）
- Fluent 外观：Launcher 用 `DesktopAcrylicController`（Thin，按主题调 Tint/Luminosity）+ 窗口区域圆角，
  不画面板描边、并用 `DWMWA_BORDER_COLOR = NONE` 去掉 Win11 的 1px 窗口边框；
  设置窗口用 `MicaBackdrop` + 自定义标题栏；
  颜色全部走 WinUI 主题资源，`spot_config.theme`（system/light/dark）由设置页切换并即时应用到所有窗口
- 动效：面板缩放+上浮+淡入、收起淡出后才隐藏、结果图标选中时抬升、底部高亮展开、搜索框聚焦光晕、设置页分区切换淡入
- WinUI 外壳源码：App、LauncherWindow、ManagerWindow（九分区设置页）、中英文资源
- 交付：`installer/SpotSearching.iss` + `scripts/package.ps1` 生成便携 zip、按用户安装包、`latest.json` 与 SHA-256；
  `UpdateService` 负责 HTTPS 清单、通道过滤、哈希/可选 Authenticode 校验与缓存回滚；
  `platform::InstallCrashHandler` 写 minidump，设置页「高级」可导出诊断包

尚未完成的外部验证（代码与构建配置已就绪）：

| 项 | 说明 |
| --- | --- |
| 发布签名 | 需发布环境提供 Authenticode 证书，签名后把清单 `signatureRequired` 设为 true |
| 干净 Windows 10 1809 | 安装包已 app-local 带 VC++ 运行库，仍需在 1809 虚拟机做一次安装/启动验收 |
| GitHub Actions `ui` job | 已配置 Release 外壳构建与产物上传，首次远程运行待确认 |
| 真实外部服务 | 真实 LLM / Embedding 服务商、`llama-server`、Bing RSS、HTTPS 更新源均未端到端实测 |

环境与验证现状：

- 工具链已齐备：VS 2026 Build Tools（MSVC 14.52）+ Windows SDK 10.0.26100 + CMake 4.4 + Ninja + vcpkg
- 原生层（`spot_core` / `spot_platform` / `spot_services` / `spot_ui` / 测试）已实际构建并通过测试
- WinUI 外壳**已在纯 Build Tools 下构建并运行**（无需完整 VS IDE、无需 UAP 工作负载）：
  - 界面走运行时 XAML，`.xaml` 不参与编译，构建后复制到 `xaml\`；
  - `App` 实现 `IXamlMetadataProvider`（委托 `XamlControlsXamlMetaDataProvider`），否则
    `XamlControlsResources` 会因找不到 `AcrylicBackgroundFillColorDefaultBrush` 抛错；
  - 主题字典在 `OnLaunched` 里合并（构造期赋值会抛 `E_UNEXPECTED`）；
  - 不启用预编译头（C1853 + 大 PCH 会让 cl 长时间无输出）；
  - Debug 必须链接 vcpkg 的 `debug\lib`（`spdlogd.lib`/`fmtd.lib`），混用 Release 版会因
    两套 CRT 堆在启动期报 `0xC0000374`；
  - 构建期把 vcpkg 运行库 DLL 复制到 exe 同目录，否则启动报「找不到 yyjson.dll」；
  - PRI 必须命名为 `resources.pri`（`ProjectPriFileName`）：非打包应用的 MRT 只认这个名字。
  细节与踩坑记录见 `docs/features/01-build-system.md`。
- 首次启动打开设置窗口；搜索面板（Launcher）无标题栏、常驻隐藏，由 `Ctrl+Alt+Space`、托盘或再次运行程序唤起；
  托盘菜单提供「打开设置 / 退出」，关闭设置不退出进程（见 `platform::ShellEvents`）。
- 首次在新机器构建时优先排查：`PlatformToolset`、`WindowsTargetPlatformVersion`、vcpkg 目录

---

## 9. 提交与同步约束（强制）

**任何新增或修改的文件，改完必须立即入库**：不允许把未跟踪或未提交的改动留在工作区跨任务累积。

执行方式（二选一）：

```powershell
./scripts/sync.ps1                                    # 自动 add + 提交，按文件数生成提交信息
./scripts/sync.ps1 -Message "feat(core): 支持前缀索引"  # 指定提交信息
./scripts/sync.ps1 -DryRun                            # 只预览将要提交的内容
```

规则：

1. 一个逻辑变更一个提交；提交信息用 `type(scope): 摘要`（feat / fix / build / chore / docs / test）。
2. **不需要入库的文件，先补 `.gitignore` 再提交**，不靠"先 add 再 reset"掩盖。
   典型产物：`out/`、`build/`、`cmake-build-*/`、`.vcpkg/`、`vcpkg_installed/`、
   `apps/launcher/x64/`、`obj/`、`*.winmd`、`*.pri`、`*.log`、`*.exe|dll|lib|pdb`。
3. `sync.ps1` 会拦截疑似构建产物：命中就中止，并列出文件；确认是例外才用 `-Force`。
4. 只做本地提交，**禁止自动 push**；推送由人决定。
5. 脚本编码保持 **UTF-8 with BOM**，否则 Windows PowerShell 5.1 解析中文会报语法错误。

---

## 10. 提交前自检

- [ ] `./scripts/build.ps1 -Config Debug` 与 `./scripts/test.ps1` 通过
- [ ] `./scripts/check.ps1` 通过（零编译警告、格式无差异；`-Tidy` 无新增问题）
- [ ] 新增文案在中英文 resw 中都存在
- [ ] 新增错误码在 UI 映射表中有对应资源键
- [ ] 新公共 C API 有 `interop.hpp` 封装与测试
- [ ] 未在 core 中引入被禁止的依赖
- [ ] 改动已同步入库，`git status` 干净（或已补全 `.gitignore`）
