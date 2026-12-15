[![Platform](https://img.shields.io/badge/Platform-Windows%2010%201809%2B-0078D4?style=flat-square)](#)
[![C17](https://img.shields.io/badge/C-17-283593?style=flat-square)](#)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?style=flat-square)](#)
[![WinUI 3](https://img.shields.io/badge/UI-WinUI%203-0067C0?style=flat-square)](#)
[![CMake](https://img.shields.io/badge/Build-CMake%20%2B%20Ninja-064F8C?style=flat-square)](#)
[![vcpkg](https://img.shields.io/badge/Deps-vcpkg-FFB000?style=flat-square)](#)

[![SQLite FTS5](https://img.shields.io/badge/SQLite-FTS5-003B57?style=flat-square)](#)
[![WinHTTP](https://img.shields.io/badge/HTTP-WinHTTP-0078D4?style=flat-square)](#)
[![OLE DB](https://img.shields.io/badge/Search-OLE%20DB-5C2D91?style=flat-square)](#)
[![NTFS USN](https://img.shields.io/badge/Index-NTFS%20MFT%20%2F%20USN-4B4B4B?style=flat-square)](#)
[![Plugin ABI](https://img.shields.io/badge/Plugins-C%20ABI%20v1-6A1B9A?style=flat-square)](#)

[![Tests](https://img.shields.io/badge/tests-275%20passed-brightgreen?style=flat-square)](docs/planning/progress.md)
[![Progress](https://img.shields.io/badge/progress-100%25%20%2829%2F29%29-blue?style=flat-square)](docs/planning/progress.md)
[![CI](https://img.shields.io/badge/CI-format%20%2B%20build%20%2B%20package-success?style=flat-square)](.github/workflows/ci.yml)
[![Warnings](https://img.shields.io/badge/MSVC-warnings%20as%20errors-informational?style=flat-square)](docs/architecture/boundaries.md)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue?style=flat-square)](LICENSE)

# SpotSearching

Windows 桌面搜索启动器（类 macOS Spotlight）：全局快捷键唤起，输入即出结果的渐进式检索，覆盖应用、文件与可选 AI / 网络搜索 / 插件扩展。

项目基于 **C17 + C++20 + WinUI 3 + CMake** 开发

> 项目当前进度：29 项功能（F01–F29）已全部完成，加权完成度 **100%**；CTest **275/275** 通过。交付项包含 Inno Setup 安装包、基于 HTTPS 清单的在线更新与回滚、CI 外壳构建与产物归档、崩溃转储与诊断包。进度见 [progress.md](docs/planning/progress.md)，明细见 [todolist.md](docs/planning/todolist.md)。

---

## 项目需求说明

### 背景与目标

| 项 | 说明 |
| --- | --- |
| 一句话介绍 | 「SpotSearching」是一个类 macOS Spotlight 的 Windows 桌面搜索启动器，支持渐进式搜索应用和文件，并可选择加入 AI 与插件扩展 |
| 解决什么问题 | Windows 自带搜索响应慢，应用与文件入口分散，找文件要反复切换开始菜单和资源管理器；通过一个全局快捷键统一检索，输入即出结果，减少查找与启动成本 |
| 目标用户 | 需要高频启动应用、快速定位文件的 Windows 10/11 用户，如开发者、学生和日常办公人群 |
| 设计原则 | 本地优先、默认零出站、普通搜索不依赖 AI；结果渐进返回、可取消；扩展能力以独立进程隔离 |

### 功能需求

完整明细与勾选状态见 [todolist.md](docs/planning/todolist.md)。

| 编号 | 功能 | 需求要点 | 状态 |
| --- | --- | --- | --- |
| F01–F02 | 构建与仓库规范 | CMake 多目标、CMakePresets、vcpkg manifest 固定 baseline、构建/测试/检查脚本、改动入库约束 | 已完成 |
| F03–F05 | 匹配、评分、L1 引擎 | 七种匹配规则（含 Unicode 大小写折叠、拼音/首字母/多音字）；整数定权评分；内存 Top-K 与倒排索引 | 已完成 |
| F06–F10 | 缓存、线程池、配置、C ABI、调度 | L0 LRU 缓存与持久化；取消源与任务超时；JSON 配置原子写与热生效；C ABI + RAII；渐进批次与跨层融合重评分 | 已完成 |
| F11–F14 | 平台层、国际化、双窗口 | AppPaths、UTF 转换、spdlog 日志；中英文 `.resw` 运行时切换；Launcher 面板与九分区 Manager 设置窗 | 已完成 |
| F15 | 窗口行为 | 命名互斥体单实例、全局快捷键 `Ctrl+Alt+Space`、托盘常驻、失焦隐藏、再次唤起聚焦 | 已完成 |
| F16 | 应用发现 | 开始菜单 `.lnk`、注册表 App Paths、`shell:AppsFolder` 打包应用；稳定路径 ID、别名合并、图标提取与热更新 | 已完成 |
| F17–F19 | 索引与第三方来源 | SQLite WAL + FTS5 索引；NTFS MFT/USN 与目录监控、特权索引服务；Windows Search（OLE DB）接入与降级 | 已完成 |
| F20–F22 | 设置、数据与外观 | 设置页控件与热生效；历史与 L0 持久化；明暗主题、亚克力/Mica 背景与动效 | 已完成 |
| F23–F25、F29 | AI 能力 | Provider 能力位与 18 家预设、四种请求格式；llama.cpp sidecar；大模型语义搜索；文件内容向量索引（需显式授权目录） | 已完成 |
| F26 | 网络搜索 | 默认关闭；Bing RSS 解析、保留来源链接与站点名；可选 AI 摘要，失败自动降级 | 已完成 |
| F27 | 插件宿主 | 纯 C ABI v1、能力声明与授权、每插件独立工作进程崩溃隔离、示例插件 | 已完成 |
| F28 | 打包、更新与 CI | Inno Setup 按用户安装、便携 zip、`latest.json` 自动更新（SHA-256 + 可选 Authenticode、缓存回滚）、CI 外壳构建归档、minidump 与诊断包 | 已完成 |

### 非功能需求

| 维度 | 要求与落地 |
| --- | --- |
| 平台 | Windows 10 1809 及以上 x64；WinUI 3 外壳单 exe 双窗口，运行时加载 XAML，不依赖完整 VS IDE |
| 响应性能 | 输入提交毫秒级；结果按来源分片返回；索引任务可暂停、恢复、取消；百万文件名检索走 Release 基准验证（不含磁盘枚举与 UI） |
| 隐私与安全 | 未配置 AI 时无模型加载、无网络请求；文件内容上传前必须显式逐目录授权；密钥只存 Credential Manager / DPAPI，不落 JSON；网络搜索默认关闭 |
| 稳定性 | 插件崩溃只终止其独立工作进程并自动禁用；AI 请求异常不影响普通搜索；索引快照原子发布，避免在途查询读到半成品 |
| 可维护性 | C ABI 隔离核心与业务层；MSVC 警告即错误；clang-format 由 CI 强制；文档与清单随功能同步更新 |
| 国际化 | 中英文资源文件同步维护；核心层只返回错误码，界面文案统一来自资源层；缺失 key 回退 |
| 兼容性 | 普通权限自动降级到目录扫描；无 Windows Search / 无 NTFS 权限时静默跳过或降级，不阻塞本地搜索 |
| 交付与更新 | 安装包按用户部署，无需管理员权限，自带 WinAppSDK 自包含文件与 VC++ 运行库；更新走 HTTPS 清单，安装前校验 SHA-256（可选强制 Authenticode），保留旧安装包可回滚 |

---

## 技术方案

### 总体架构

采用 **C17 核心 + C++20 服务/平台层 + WinUI 3 外壳** 的分层单体架构：核心算法不依赖 C++ 运行时与 UI，经纯 C ABI 向上暴露；服务层编排索引、AI、网络与插件；外壳只负责窗口、渲染与输入。

```text
apps/launcher   WinUI 3 外壳（C++/WinRT，运行时 XAML，单 exe 双窗口）
      │
ui/             ViewModel 与资源逻辑（无 XAML 依赖，可独立单测）
      │
services/       搜索调度、应用发现、索引服务、AI Provider、向量索引、网络搜索、插件宿主
      │
platform/windows  Win32 / Shell / 注册表 / USN / OLE DB / WinHTTP / 凭据管理器 / 子进程
      │
core/           C17：匹配、评分、L1 引擎、L0 缓存、SQLite/FTS5、配置、历史、线程池
                （core/cpp 提供 RAII 封装与读写锁）
```

### 分层职责

| 模块 | 语言 | 职责 |
| --- | --- | --- |
| `core/` | C17 | 匹配与评分、L1 内存引擎、L0 查询缓存、目录/文件索引、SQLite FTS5 封装、配置读写、历史记录、线程池与取消源 |
| `platform/windows/` | C++20 | 路径与 AppPaths、UTF-8↔UTF-16、日志、Shell 打开与图标、全局热键、目录扫描与变化通知、NTFS MFT/USN、Windows Search、WinHTTP、凭据存储、子进程 |
| `services/` | C++20 | 搜索协调器与融合、应用发现、文件索引服务、索引协调器、语义搜索、Embedding 内容索引、Web 搜索、插件宿主 |
| `ui/` | C++20 | `LauncherViewModel`、分来源徽标、文案格式化、批次合并与排序 |
| `apps/launcher/` | C++/WinRT | Launcher 与 Manager 窗口、设置页、图标池、输入处理、主题与动效 |
| `plugins/` | C ABI v1 | 插件 SDK 头文件、独立工作进程 `spot_plugin_worker`、示例插件与测试夹具 |

### 核心技术决策

| 领域 | 方案 |
| --- | --- |
| 匹配 | 七种规则按质量分带短路：精确 1000、前缀 800–880、单词前缀 700–750、首字母 600–640、子串 450–520、拼音 420–440、模糊 300–400；UTF-8 码点边界安全；内置 Unicode 简单大小写折叠表与 Unihan 拼音表（CJK + 扩展 A，含多音字主/次读音，ü→v） |
| 评分与排序 | 整数定权：匹配 700 / 新鲜度 150 / 频次 120（50 次饱和）/ 来源 30，`pinned` 额外 +1100；稳定排序（score 降序、同分 id 升序） |
| Search Fusion | 按规范化 key 去重（路径走稳定路径 ID、网页走小写去尾斜杠 URL、否则标题）；同一实体来自 N 个不同来源加 `min((N-1)×25, 75)` 分；幂等；ViewModel 保留未融合原始候选，按批重算 |
| L1 引擎 | 动态数组 + id→slot 开放寻址哈希（墓碑与重哈希）；达到 256 条后维护折叠码点 + 拼音字母倒排表，查询取最小倒排表 + 64 位 Bloom 位图预筛，再由匹配器确认；低于阈值或分配失败回退线性扫描 |
| L0 缓存 | LRU 容量上限 + 时间剪枝；命中标记 `SPOT_SOURCE_CACHE`；SQLite 快照持久化，启动恢复、退出保存 |
| 调度 | Query ID 单调递增，旧批次丢弃；L0→L1→L2→L3 渐进批次与 `is_final`；每协调器最多一个待执行查询合并；取消源随查询传递，任务超时自动取消 |
| SQLite 索引 | WAL + 单写连接 + 读连接池；schema v2（`items`、`items_fts` 外部内容 FTS5、`meta` 版本）；FTS5 触发器保持一致；逐词前缀查询、`bm25` 排序、`progress_handler` 支持取消；迁移失败才重建 |
| 文件索引 | 自建内存不可变快照 + 按根目录分片 `.shard` 复用；目录森林 Euler 序 O(1) 子树判断；码点倒排 + 前缀二分 + Top-K 最差堆；`ReadDirectoryChangesW` 热更新；有权限时用 NTFS MFT/USN 检查点跨重启增量，特权场景由 LocalSystem 命名管道服务提供，无权限自动降级；统一排除 `Tencent Files` / `xwechat_files` / `WXWork` 等高噪声目录 |
| 应用发现 | 枚举用户与公共开始菜单 `.lnk`、HKLM/HKCU 的 32/64 位 App Paths、`shell:AppsFolder`；FNV-1a 64 生成稳定路径 ID 并合并别名；后台异步填充 L1，监听变化增量更新 |
| 界面与交互 | WinUI 3 + C++/WinRT，运行时 XAML 载入；`DispatcherQueue` 切回 UI 线程；结果控件合并刷新、按 id 复用图标单元、空闲预热；独立 2 线程 COM 图标池（`IShellItemImageFactory`）+ `WriteableBitmap` 256 项缓存；支持 Esc 隐藏清空、F3 本地文本/PNG 预览 |
| 主题与国际化 | `DesktopAcrylicBackdrop`（Launcher）/ `MicaBackdrop`（Manager）与圆角窗口、出入场动效，适配系统高对比度与“减少动画”；MRT Core `ResourceLoader` 切换 `zh-CN` / `en-US`；Fluent 资源画刷明暗主题即时切换 |
| 配置与持久化 | yyjson 读写 `%LOCALAPPDATA%\SpotSearching\config\settings.json`；同目录临时文件 + 原子替换；加载时钳制越界；`Reload()` 重读失败保留旧配置；保存后立即热生效 |
| AI 框架 | `AiProvider` 能力位（Chat / Embedding / Rerank / Query）；18 家内置预设 + 自定义端点；四类请求格式：OpenAI 兼容、Anthropic Messages、Gemini、Ollama；WinHTTP 超时/取消/重试；密钥只在凭据管理器 |
| 本地模型 | `LlamaSidecar` 按需启动 `llama-server` 子进程，健康检查、崩溃重启与次数上限、空闲卸载；回环 HTTP/1.1 OpenAI 兼容端点 |
| 语义与向量 | 语义搜索只发送本地候选元数据清单，解析编号 JSON 并丢弃越界/重复结果；内容向量索引仅对显式授权目录提取文本，FNV-1a 内容哈希、1200 字节重叠分块（≤32 KiB/文件），版本化 `vectors.bin`（`SPOTVEC1`）原子写、增量同步与内存余弦检索，不保存原文 |
| 网络搜索 | `WebSearchProvider` 抽象 + 默认 `BingRssWebSearchProvider`（GET、6s 超时、可取消）；解析 RSS 的 CDATA/实体、清洗 HTML、URL 去重、提取站点名；结果映射为 `SPOT_SOURCE_WEB`；可选 Chat 摘要，失败降级为标题、站点与链接 |
| 插件宿主 | 纯 C ABI v1 入口 `spot_plugin_entry` 双向校验 `kPluginAbiVersion`；结构/导出表/元数据/能力位校验；每插件一个 `spot_plugin_worker.exe` 子进程，匿名管道私有帧协议（单帧 ≤16 MiB）；仅授予声明的 `SearchSource` 能力；崩溃或超时终止工作进程并禁用该插件；默认不启用，状态持久化到 `plugins.enabled` |
| 交付与更新 | Inno Setup 按用户安装到 `%LOCALAPPDATA%\Programs\SpotSearching`；`package.ps1` 收集 WinAppSDK 自包含 DLL、vcpkg DLL、`resources.pri`、`xaml\` 与 app-local VC++ 运行库；`latest.json` 经 HTTPS 分发，下载校验 SHA-256（清单可要求 Authenticode），安装器自复制到 `update\cache` 供回滚；未处理异常与 `std::terminate` 写 minidump，「高级」页导出诊断包 |

### 数据与目录

| 路径 | 内容 |
| --- | --- |
| `%LOCALAPPDATA%\SpotSearching\config\settings.json` | 用户配置（主题、语言、索引目录、结果上限、AI / 网络 / 向量 / 插件 / 更新开关） |
| `%LOCALAPPDATA%\SpotSearching\data\` | `spotsearching.db`（L2 索引与 FTS5）、`history.db`、`files.usn`、`vectors.bin` 等 |
| `%LOCALAPPDATA%\SpotSearching\plugins\` | 插件 DLL 目录，只加载其中的 `.dll` |
| `%LOCALAPPDATA%\SpotSearching\logs\` / `cache\` / `models\` | 轮转日志、缓存、本地模型目录 |
| `%LOCALAPPDATA%\SpotSearching\crashes\` | 崩溃 minidump 与文本摘要 |
| `%LOCALAPPDATA%\SpotSearching\update\cache\` | 下载的安装包与回滚副本 |
| `%LOCALAPPDATA%\SpotSearching\diagnostics\` | 导出的诊断包（zip，打包失败时保留文件夹） |

---

## 主要功能

### 渐进式搜索与排序

* L0 查询缓存 → L1 内存引擎 → L2 SQLite 索引 → L3 深度源分批返回，`is_final` 标记结束
* 七种匹配规则 + Unicode 大小写折叠 + 拼音全拼/首字母/多音字组合
* 固定权重评分 + 跨层 Search Fusion 去重与多来源共识重评分
* 输入代次隔离与旧查询丢弃，结果上限统一生效

### 应用与文件检索

* 自动收集开始菜单快捷方式、App Paths 与打包应用，按稳定路径 ID 合并并保留别名
* 扫描默认目录和自定义目录建立索引，目录变化热更新；有权限时用 NTFS MFT/USN 与特权服务加速，无权限自动降级
* 智能排除聊天应用等高噪声目录；按根目录分片缓存，未变化分片零重建
* 可选接入 Windows Search（OLE DB），结果与自建索引统一路径 ID 去重

### 快捷启动与桌面交互

* 全局快捷键唤醒、命名互斥体单实例、托盘常驻、失焦隐藏、再次唤起聚焦并清空输入
* 结果按应用 / 文件 / 文件夹 / 网络等分区展示，带来源徽标与副标题，支持键盘回车、上下键与 Esc
* 支持 F3 预览本地文本与 PNG 图片；图标由独立 COM 池异步提取并缓存
* 亚克力 / Mica 背景、圆角窗口、出入场与分区切换动效，适配系统主题、高对比度与“减少动画”

### 设置中心与个性化

* 管理窗口九个分区：常规、索引、搜索、AI、网络搜索、插件、外观、语言、高级
* 结果上限、索引目录、主题、语言、快捷键、各扩展开关保存后立即生效
* 中英文文案运行时切换；索引任务可暂停 / 恢复 / 重建

### 可选 AI、网络搜索与插件

* 文件内容向量索引与语义搜索均在设置页独立开启；未开启或未授权目录时零出站请求
* 网络搜索默认关闭，开启后明确标注“网络搜索”来源；摘要可单独关闭，失败自动降级
* 插件默认禁用，在设置页启用 / 禁用 / 重新扫描；崩溃插件自动隔离且不影响其他插件与本地搜索

### 安装、更新与诊断

* 安装包按当前用户安装，无需管理员权限；自带 WinAppSDK 自包含文件与 VC++ 运行库，卸载保留用户数据
* 启动后按配置的 HTTPS 清单检查更新，发现新版本发托盘通知；下载后校验 SHA-256，清单要求时再校验 Authenticode，确认后静默安装
* 安装器把自身复制到更新缓存，设置页可回滚到更低版本；崩溃写 minidump，「高级」页可导出日志与诊断包

---

## 项目结构

```text
core/                       C17 核心：匹配、评分、引擎、缓存、配置、历史、FTS5
core/cpp/                   C++ RAII 封装与 C ABI 桥接
platform/windows/           Win32 / Shell / 注册表 / USN / OLE DB / WinHTTP / 凭据 / 子进程
services/                   调度与融合、应用发现、索引服务、AI、向量、网络搜索、插件宿主
ui/                         ViewModel 与无 WinUI 依赖的 UI 逻辑
apps/launcher/              WinUI 3 外壳：LauncherWindow、ManagerWindow、设置页
apps/index_service/         可选特权索引服务（LocalSystem）
plugins/sdk/                插件 C ABI 头文件（v1）
plugins/worker/             独立插件工作进程
plugins/examples/           示例插件
tests/                      GoogleTest 用例（core / services / ui）
installer/                  Inno Setup 安装包脚本
scripts/                    build.ps1、test.ps1、check.ps1、run.ps1、package.ps1、sync.ps1
docs/                       架构边界、功能细节、规划与进度
```

---

## 快速开始

前置条件：

1. Visual Studio 2022/2026 Build Tools，「使用 C++ 的桌面开发」工作负载（无需完整 VS IDE）
2. CMake ≥ 3.28、git
3. 构建 UI 不需要额外的「Windows 应用程序开发」工作负载：外壳使用运行时 XAML

```powershell
./scripts/build.ps1 -Config Debug      # 构建原生库 + WinUI 外壳
./scripts/test.ps1                     # 构建 Debug 并运行 ctest
./scripts/check.ps1                    # 编译警告检查 + 代码格式检查（-Tidy 追加 clang-tidy）
./scripts/run.ps1                      # 构建并启动应用
./scripts/package.ps1 -Config Release  # 生成便携 zip、安装包、latest.json 与 SHA256SUMS.txt
```

`package.ps1` 需要 Inno Setup 6（`ISCC.exe`）；只想要便携包时加 `-SkipInstaller`。生成物位于 `out/package\`：
安装包、便携 zip、`latest.json`、`SHA256SUMS.txt`。安装包按当前用户安装到
`%LOCALAPPDATA%\Programs\SpotSearching`，升级覆盖安装，用户数据保留在 `%LOCALAPPDATA%\SpotSearching`。
发布自动更新时用 `-BaseUrl https://…` 生成清单里的安装包地址。

CLion 用户可直接使用仓库内的 `Run SpotSearching` / `Build Native (Debug)` / `Test All` 运行配置。

## 测试与验证

[![CTest](https://img.shields.io/badge/CTest-275%2F275%20Debug-brightgreen?style=flat-square)](docs/planning/progress.md)
[![Werror](https://img.shields.io/badge/MSVC-warnings%20as%20errors-informational?style=flat-square)](.github/workflows/ci.yml)

* GoogleTest + CTest 统一调度，共 **275** 项用例；Debug 配置 `SPOT_WARNINGS_AS_ERRORS=ON` 编译通过
* 单测覆盖：Unicode 折叠/拼音、引擎倒排一致性、线程池超时、跨层融合、索引与快照、AI / 向量 / 网络 / 插件宿主、更新清单与下载校验、诊断包
* 部分实机验证：应用发现、目录热更新、特权索引服务、主题与语言切换、文件预览、设置热生效、安装/卸载
* Release 原生层与外壳已构建通过；安装包已静默安装、启动与卸载验证
* 尚未端到端实测：真实 LLM / Embedding 服务商、真实 `llama-server`、真实 Bing RSS 请求、真实 HTTPS 更新源、干净 Windows 10 1809 安装

## 文档

| 文档 | 内容 |
| --- | --- |
| [AGENTS.md](AGENTS.md) | 技术决策、代码规范、改动指引（Agent 与人类协作者必读） |
| [docs/architecture/boundaries.md](docs/architecture/boundaries.md) | 技术实现边界：分层依赖、ABI、线程、存储、AI、插件 |
| [docs/planning/todolist.md](docs/planning/todolist.md) | 全部功能条目与完成状态 |
| [docs/planning/progress.md](docs/planning/progress.md) | 进度统计、验证状态与风险 |
| [docs/features/](docs/features/) | 每个功能的实现细节 |

## 技术栈

| 技术 | 用途 |
| --- | --- |
| C17 | 核心搜索、评分、缓存、配置、SQLite 索引 |
| C++20 | 平台层、服务层、UI 逻辑 |
| WinUI 3 + C++/WinRT | 桌面界面与窗口（运行时 XAML） |
| CMake + Ninja | 原生层构建与预设（debug / release / relwithdebinfo / test） |
| MSBuild | WinUI 外壳构建 |
| vcpkg | 第三方依赖（yyjson、spdlog、sqlite3[fts5]、gtest） |
| SQLite + FTS5 | L2 全文索引、历史与 L0 快照持久化 |
| WinHTTP | AI Provider、网络搜索与更新清单请求 |
| OLE DB | Windows Search 接入 |
| BCrypt / WinTrust | 更新包 SHA-256 与 Authenticode 校验 |
| DbgHelp | `MiniDumpWriteDump` 崩溃转储 |
| Inno Setup | 按用户安装包生成（`installer/SpotSearching.iss`） |
| GoogleTest + CTest | 单元测试与调度 |
| clang-format / clang-tidy | 格式与静态检查（CI 强制） |

## 参与贡献

欢迎各种形式的贡献！欢迎提交 issues 和 pull requests。

在使用 Agent 开发本项目之前，请先让您的 Agent 遵循 [AGENTS.md](AGENTS.md)。

## 开源许可

[![License](https://img.shields.io/badge/License-Apache_2.0-blue?style=flat-square)](LICENSE)

本项目基于 [Apache License 2.0](LICENSE) 开源，请遵循开源许可进行二次开发。
