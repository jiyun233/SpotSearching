# TODO 清单

> 状态约定：`[x]` 已完成并验证 · `[~]` 部分完成 · `[ ]` 未开始
> 功能编号 `Fxx` 全局唯一；"细节"列指向 `docs/features/` 下的实现说明。
> 进度汇总见 [progress.md](progress.md)。新增条目必须同时更新进度表。

---

## P0 · 工程与基础设施

### F01 构建系统与依赖管理 `[x]`
- [x] CMake 目标划分：`spot_core` / `spot_core_cpp` / `spot_platform` / `spot_services` / `spot_ui`
- [x] `CMakePresets.json`：debug / release / relwithdebinfo / test
- [x] 产物路径契约：`out/build/<preset>/lib`
- [x] vcpkg manifest + 固定 `builtin-baseline`
- [x] 本地 `.vcpkg/` bootstrap，依赖装到 `out/vcpkg_installed/`
- [x] `scripts/build.ps1`（Launch-VsDevShell 激活 + CMake + MSBuild）
- [x] `scripts/test.ps1`（构建 + ctest）
- [x] `scripts/run.ps1` + CLion 运行按钮（`.idea/runConfigurations`：Run / Build / Test）
- [x] MSVC 2026 / Windows SDK 26100 实机编译通过
- [x] MSBuild 构建 WinUI 外壳（运行时 XAML：Build Tools 直接构建，无需完整 VS IDE）
- [x] CI 流水线（并入 F28）

细节：[01-build-system.md](../features/01-build-system.md)

### F02 仓库规范与文档 `[x]`
- [x] `.gitignore`、`git init`（main 分支）
- [x] `LICENSE`（Apache-2.0）
- [x] `AGENTS.md`（现状与改动指引）
- [x] `docs/architecture/boundaries.md`（硬约束）
- [x] 改动自动入库约束：`AGENTS.md` 第 9 节 + `scripts/sync.ps1`（拦截构建产物）
- [x] 规划文档：本清单 + 进度表 + 功能细节
- [x] `README.md`（对外介绍；截图待补）

---

## P1 · 搜索核心

### F03 匹配算法 `[x]`
- [x] exact / prefix / word-prefix / acronym / substring / pinyin / fuzzy 七种规则
- [x] 质量分带单调（1000 / 800-880 / 700-750 / 600-640 / 450-520 / 420-440 / 300-400）
- [x] UTF-8 码点边界安全，不切进多字节字符
- [x] 模糊匹配密度阈值（≥ 0.5）
- [x] 单元测试覆盖各规则与边界
- [x] 非 ASCII 大小写折叠：core 内置 Unicode 简单大小写折叠表（CaseFolding C/S），文件与 L1 应用同一匹配路径生效
- [x] 拼音/首字母：Unicode Unihan 拼音表（CJK + 扩展 A，多音字次读音）；支持全拼、首字母、混合英文与多音字组合

细节：[03-matching.md](../features/03-matching.md)

### F04 评分与排序 `[x]`
- [x] 权重：匹配 700 / 新鲜度 150 / 频次 120 / 来源 30
- [x] 频次在 50 次饱和；`pinned` 额外 +1100 保证置顶
- [x] 稳定排序（score 降序，同分 id 升序），归并实现
- [x] 按 id 去重保留最高分且保持相对顺序
- [x] 截断到结果上限
- [x] 单元测试（分量、饱和、置顶、空输入）

细节：[04-scoring.md](../features/04-scoring.md)

### F05 L1 内存引擎 `[x]`
- [x] 条目增删，id 唯一（重复返回 `ALREADY_EXISTS`）
- [x] 四字段探测：标题 100% / 别名 95% / 副标题 90% / 路径 85%
- [x] 查询未命中即丢弃，结果排序 + 去重 + 截断
- [x] 搜索过程检查取消源
- [x] 倒排/前缀索引（达到 256 条阈值后维护折叠码点 + 拼音字母倒排表，最小倒排表 + Bloom 位图过滤候选）

细节：[05-l1-engine.md](../features/05-l1-engine.md)

### F06 L0 查询缓存 `[x]`
- [x] 查询 → 条目列表，重复记录累加使用次数
- [x] LRU 淘汰（容量上限）+ 按时间剪枝
- [x] ASCII 大小写不敏感键，缓存自持字符串副本
- [x] 命中批次标记为 `SPOT_SOURCE_CACHE`
- [x] 持久化到磁盘（F21，SQLite 快照，启动加载、退出保存）

细节：[06-l0-cache.md](../features/06-l0-cache.md)

### F07 线程池与取消 `[x]`
- [x] 固定线程数（1..64），有界队列
- [x] 取消源：引用计数 + `Interlocked`，可跨任务共享
- [x] 出队与执行前双重取消检查
- [x] 队列满返回 `BUFFER_TOO_SMALL`，上层内联降级
- [x] 单元测试（全部执行、取消跳过、非法配置）
- [x] 任务超时控制（`spot_thread_pool_submit_with_timeout`，单定时线程按截止时间取消任务取消源，排队超时任务直接跳过）

细节：[07-scheduler.md](../features/07-scheduler.md)

### F08 配置持久化 `[x]`
- [x] JSON 读写（yyjson），UTF-8 路径经 `_wfopen`
- [x] 默认值、越界钳制（结果数 1..200、日志等级 0..5）
- [x] 未知字段忽略，向前兼容
- [x] 索引目录增删与去重
- [x] round-trip / 损坏文件 / 缺失文件测试
- [x] 原子写（临时文件 + rename，F21）
- [x] 运行时热生效（F21，保存后立即应用；`Reload()` 重新读盘）

细节：[08-configuration.md](../features/08-configuration.md)

### F09 C ABI 与 RAII 封装 `[x]`
- [x] 全部句柄 opaque，`spot_status` 表达失败
- [x] `spot_str` 借用语义与所有权规则
- [x] `interop.hpp`：Engine / QueryCache / Config / ThreadPool / CancelSource / ResultList
- [x] 无异常穿越 C 边界，包装层 `noexcept`
- [ ] ABI 兼容性检查脚本（F27 插件前）

细节：[02-c-abi.md](../features/02-c-abi.md)

### F10 渐进式搜索调度 `[x]`
- [x] Query ID 单调递增，旧批次一律丢弃
- [x] L0 同步命中 → L1 异步批次（`is_final` 标记）
- [x] 待执行查询合并（每个 coordinator 最多一个排队回调），线程池拒绝时快速失败，避免 UI 内联搜索
- [x] coordinator 退出时等待回调结束，取消后的任务仍能释放调度状态
- [x] 取消源随查询传递，新查询取消旧查询
- [x] ViewModel 侧按 id 合并、排序、选中钳制
- [x] L2（SQLite）批次接入（F17，`SPOT_SOURCE_INDEX`，与 L1 按 id 去重）
- [x] L3 源注入、结果上限、取消、最终批次；原生文件源接入
- [x] Windows Search 与插件的具体数据源（Windows Search 已接入 F19；插件源 F27 经独立工作进程与 `PluginSearchSource` 接入）
- [x] 跨层结果融合重评分（Search Fusion：规范化 key 去重 + 多来源共识加成 25/来源上限 75 + 原始候选重算，ViewModel 与测试覆盖）

细节：[09-search-coordinator.md](../features/09-search-coordinator.md)

---

## P1 · 平台与界面

### F11 平台层 `[x]`
- [x] `AppPaths`：`%LOCALAPPDATA%\SpotSearching\{config,data,cache,logs,models,plugins,crashes,update}`
- [x] UTF-8 ↔ UTF-16 转换（唯一转换点）
- [x] 日志：spdlog 轮转（5MB×3）+ core sink 桥接
- [x] `OpenWithShell`（ShellExecuteW）
- [x] 全局快捷键（F15）
- [x] 图标提取（F16，落地在 `apps/launcher/icon_provider`：Shell 图标工厂）

细节：[10-platform-layer.md](../features/10-platform-layer.md)

### F12 国际化 `[x]`
- [x] `Strings/zh-CN`、`Strings/en-US` 资源文件
- [x] MRT Core 资源上下文注入 `Strings::Lookup`
- [x] `{0}` 占位符格式化，禁止拼接句子
- [x] 缺失 key 回退为 key 本身
- [x] core 只返回错误码，不含文案
- [x] 跟随 Windows、英语、简体中文运行时切换，刷新两窗口和托盘，重启保留设置

细节：[11-i18n.md](../features/11-i18n.md)

### F13 Launcher 窗口 `[x]`
- [x] 运行时 XAML：无标题栏 Spotlight 面板，只有搜索框 + 结果列表 + 空态
- [x] ViewModel：批次合并、按分排序、选中项钳制
- [x] 键盘：Enter 打开、↑/↓ 选择、Esc 隐藏
- [x] 打开目标成功后写回 L0 缓存（学习回路）
- [x] 结果条目在代码中构建（不依赖 IDL runtimeclass）
- [x] 后台结果经 `DispatcherQueue` 切回 UI 线程
- [x] UI 刷新合并并读取最新快照，按 ID 复用图标单元；合并后的总条数遵守 `maxResults`
- [x] 空闲时逐行预热结果控件，查询替换/收起后回收复用
- [x] 快捷键唤起、失焦隐藏、隐藏时清空输入
- [x] 结果图标（请求 64×64 Shell 像素，48 DIP 图标居中放在 60 DIP 圆角方框中）
- [x] 应用数据源（F16 应用发现 → L1/L2）
- [x] 亚克力材质 + 圆角窗口 + 圆角搜索框与分类图标网格
- [x] Thin 亚克力控制器（更接近 Spotlight 的透视感）+ 无描边窗口 + 发丝分隔线
- [x] 出入场动效（缩放 + 上浮 + 淡入 / 淡出后隐藏）、结果增删过渡、聚焦光晕、空态淡入
- [x] 主题跟随设置（跟随系统 / 浅色 / 深色）
- [x] 文件数据源（F18，内存快照 + 默认/自定义目录后台采集）
- [x] 文件内容预览：选中文件后按 F3 或点预览按钮，后台读取本地文本和图片，Esc 返回搜索结果

细节：[12-launcher-window.md](../features/12-launcher-window.md)

### F14 Manager 窗口 `[x]`
- [x] NavigationView 九个分区骨架（带 SymbolIcon）
- [x] 分区标题/描述走 resw（中英）
- [x] 与 Launcher 同进程，关闭后应用继续驻留托盘
- [x] 「常规」页：全局快捷键编辑（默认 `Ctrl+Alt+Space`）+ 校验 + 保存
- [x] Mica 材质 + 自定义标题栏 + 卡片式布局 + 分区切换动效
- [x] 「常规」页：主题选择（跟随系统 / 浅色 / 深色），立即生效并写配置
- [x] 九个分区都有可操作的内容，包括主题、语言、本地模型和插件目录、浏览器搜索和日志入口
- [x] 目录管理、索引状态、配置读写联动（F20/F21）

细节：[13-manager-window.md](../features/13-manager-window.md)

---

## P2 · 窗口行为

### F15 全局快捷键、托盘与单实例 `[x]`
- [x] 命名互斥体检测重复启动
- [x] 全局快捷键注册/注销（独立消息线程，默认 `Ctrl+Alt+Space`）
- [x] 快捷键冲突或格式非法时保留原值并提示
- [x] Launcher 失焦隐藏、再次唤起时清空并聚焦
- [x] 托盘图标 + 右键菜单（打开设置 / 退出）
- [x] 重复启动时通过托盘消息窗口唤起已有搜索面板并聚焦输入框
- [x] 现有进程退出后释放单实例互斥体，强制结束主进程后实测可重新启动

细节：[12-launcher-window.md](../features/12-launcher-window.md#单实例-f15)

---

## P3 · 应用发现

### F16 应用发现与 L1 填充 `[x]`
- [x] 开始菜单 `.lnk` 扫描（用户与公共 Programs，递归读取快捷方式信息，启动时保留参数）
- [x] `App Paths` 注册表项（HKLM 与 HKCU 的 32/64 位视图，过滤不存在的路径）
- [x] 按规范化启动目标生成稳定 ID，合并同一程序的重复项并保留搜索别名
- [x] 启动后在独立后台线程异步填充，从 L1 搜索到结果后可直接启动
- [x] 发布 L1 快照时原子切换，保留在途查询所借用的字符串
- [x] 图标提取与缓存（独立 2 worker 请求 64×64 像素，UI 回填，缓存上限 256 项；过期排队项被替换）
- [x] `shell:AppsFolder` 枚举可启动的打包应用，支持显示图标与 Shell 启动
- [x] 监听开始菜单变化，定期核对打包应用与 App Paths，增量更新 SQLite 并清理过期应用

细节：[14-indexing-and-apps.md](../features/14-indexing-and-apps.md)

---

## P5 · 索引

### F17 SQLite 索引层 `[x]`
- [x] schema（`items` 元数据表 + `items_fts` FTS5 外部内容表 + `meta` 版本表，版本 2）
- [x] WAL + 单写连接（写锁串行化）+ 读连接池（同一连接不跨线程并发）
- [x] 批量写入单事务提交，`busy_timeout` + FTS5 触发器保证元数据与索引一致
- [x] FTS5 查询（逐词 `"token"*` 前缀短语）→ 统一 item id 与评分
- [x] 检索可取消（复用 F07 的 `CancelSource`，SQLite 进度回调中断）
- [x] `interop::SqliteIndex` RAII + 读写锁，`SearchCoordinator` 增设 L2 批次
- [x] 扫描任务暂停/恢复（随 F18 的索引任务一起做）
- [x] schema 迁移脚本（v1→v2 追加 `idx_items_kind`；未来版本拒绝打开，迁移失败才重建）

细节：[14-indexing-and-apps.md](../features/14-indexing-and-apps.md#f17-l2-索引实现已落地)

### F18 文件索引与监控 `[x]`
- [x] 技术路线：自建 MFT + USN，普通权限目录采集，独立内存模糊索引
- [x] M1：紧凑父子目录、Unicode 候选过滤、前缀快速通道、Top-K、C ABI/RAII
- [x] M2：NTFS MFT/USN 已编译并在管理员宿主实测；目录扫描/变化通知、路径规范化与范围去重已验证
- [x] M3：独立索引线程、快照隔离、恢复与持久化、暂停/恢复/取消、状态
- [x] M4：默认/自定义目录、渐进文件批次、统一路径 ID、生命周期
- [x] M5：108 项 Debug/Release 测试；百万合成文件名 Release 基准（见功能文档）
- [x] 快照变更后刷新当前查询，取消/空输入不重新唤起
- [x] 排除内部数据目录与通知，旧缓存恢复校验排除范围，避免缓存反馈重建
- [x] M6：独立特权索引服务与部署（`apps/index_service`，受限命名管道 + 逐用户范围校验）
- [x] 路径分词匹配、硬链接完整枚举、跨重启 USN 检查点连续恢复
- [x] 大规模高频更新的分片/增量压实（按根分片，未变化分片零重建、零写入）
- [x] 按名称排除索引根下的应用数据目录（`Tencent Files` / `xwechat_files` / `WXWork`），扫描、NTFS 与目录通知三条路径统一生效

细节：[18-native-file-search.md](../features/18-native-file-search.md)

### F19 Windows Search 接入 `[x]`
- [x] 接口选型：OLE DB Provider `Search.CollatorDSO`（`platform/windows/windows_search`）
- [x] 查询结果映射与去重（与 F18 合并，统一规范化路径 ID）
- [x] 失败降级：Windows Search 不可用时静默跳过

细节：[14-indexing-and-apps.md](../features/14-indexing-and-apps.md#f19-windows-search)

---

## P6 · 设置界面

### F20 设置页控件 `[x]`
- [x] General（当前用户登录时静默启动、全局快捷键）
- [x] Indexing（显示默认目录、自定义目录增删、条目数、暂停/恢复与重建）
- [x] Search（所有分类合计结果数量上限，保存后立即生效）
- [x] Search（独立选择应用和本地文件来源，按相关性或在最佳匹配中按名称排序）
- [x] Appearance / Language / Advanced（主题、无障碍入口、即时切换语言、数据和日志入口）
- [x] AI / Web Search / Plugins 基础页面（查看本地模型和插件、主动在浏览器搜索）
- [x] 错误码 → 资源键映射表（`spot_status` 全覆盖）

AI Provider、网络聚合来源和插件启停分别由 F23、F26、F27 跟踪。

细节：[17-delivery-and-settings.md](../features/17-delivery-and-settings.md)

---

## P7 · 数据与运行时

### F21 历史记录与持久化 `[x]`
- [x] 查询历史、启动历史（SQLite，`core/src/history`，WAL + 单锁）
- [x] L0 缓存持久化与启动加载（SQLite 快照，启动恢复、退出保存）
- [x] 配置原子写（同目录临时文件、刷盘、原子替换）
- [x] 配置热生效（保存后立即应用；`Reload()` 重新读盘，失败保留当前配置）

细节：[17-delivery-and-settings.md](../features/17-delivery-and-settings.md)

---

## P8 · 外观

### F22 主题与动画 `[x]`
- [x] 明/暗主题跟随系统与手动覆盖（配置 `theme` + 设置页下拉框，立即生效）
- [x] 亚克力/透明背景（Launcher 用 `DesktopAcrylicBackdrop`，设置窗口用 `MicaBackdrop`）
- [x] Launcher 面板淡入上浮、结果图标方框的选中高亮淡入淡出、设置页分区切换淡入
- [x] 跟随 Windows 高对比度和动画设置，支持在应用中进一步减少动画。高对比度采用系统底色和清晰的结果选中轮廓

细节：[17-delivery-and-settings.md](../features/17-delivery-and-settings.md)

---

## P9-P11 · AI

### F23 AI Provider 框架 `[x]`
- [x] Provider 注册表与能力位（Chat/Embedding/Rerank/Query）
- [x] OpenAI 兼容实现（含超时、取消、重试策略）
- [x] 凭据存储：DPAPI / Credential Manager（禁止明文 JSON）
- [x] 失败隔离：AI 异常不影响普通搜索

### F24 llama.cpp sidecar `[x]`
- [x] 子进程生命周期：按需启动、空闲卸载、崩溃回收
- [x] 通信协议选型（HTTP / stdio JSON）
- [x] 模型目录、校验与加载状态上报

### F29 外部 LLM 接入与大模型语义搜索 `[x]`
- [x] 内置 18 家常用提供商预设（OpenAI / Anthropic / Gemini / DeepSeek / 通义千问 / 智谱 GLM / Moonshot / 火山方舟 / 硅基流动 / 百度千帆 / MiniMax / 讯飞星火 / xAI / Groq / Mistral / OpenRouter / Ollama / LM Studio），首次启动自动写入配置
- [x] 自定义请求地址与四种请求格式适配（OpenAI 兼容 / Anthropic Messages / Gemini / Ollama）
- [x] 多提供商配置、活动提供商切换、密钥存凭据管理器
- [x] 上下文构造：本地预筛候选 + 已安装应用，只发元数据
- [x] 模型回复解析与结果映射（越界、重复、非法编号丢弃）
- [x] 默认关闭 + 显式上传授权 + 查询前缀触发
- [x] 设置页：服务商管理与语义搜索开关

### F25 语义搜索与 Embedding `[x]`
- [x] 向量存储格式与索引（`vectors.bin` 版本化二进制、元数据 + f32 向量、余弦检索、原子写）
- [x] 内容索引范围与提取器（默认关闭；纯文本提取、UTF-8 分块、内容哈希、仅授权目录、增量同步）
- [x] 本地 + 网络结果融合排序（Search Fusion：规范化 key 去重、相关性排序、保留来源标签）
- [x] 上传云端前的显式授权流程（逐目录显式授权列表、设置页目录选择、未授权零请求）

细节：[15-ai.md](../features/15-ai.md)

---

## P12 · 网络搜索

### F26 Web Search 接入 `[x]`
- [x] 搜索源抽象与结果保留来源链接（`WebSearchProvider` 抽象、Bing RSS 默认实现、站点名与 URL 保留）
- [x] 摘要生成（依赖 F23 `Chat`；不可用/失败时降级为标题、站点与链接）
- [x] 默认关闭 + 明确网络提示（设置页开关与提示、`SPOT_SOURCE_WEB`「网络搜索」来源徽标）

细节：[15-ai.md](../features/15-ai.md#f26-web-search)

---

## P13 · 插件

### F27 插件宿主 `[x]`
- [x] `plugins/sdk` C ABI 头文件与 `kPluginAbiVersion` 校验（双向校验、结构/字段/重复/未知能力校验）
- [x] 插件元数据、能力声明、启用/禁用（设置页管理、`plugins.enabled` 持久化、仅授予声明且支持的 SearchSource）
- [x] 崩溃隔离方案（独立工作进程 `spot_plugin_worker.exe`，一插件一进程 + 管道帧协议；崩溃插件自动禁用不影响搜索/UI）
- [x] 示例插件（`plugins/examples/hello-source`，`spot_plugin_hello`）

细节：[16-plugins.md](../features/16-plugins.md)

---

## P14 · 交付

### F28 打包、更新与 CI `[x]`
- [x] 安装包方案（Inno Setup，unpackaged 按用户安装到 `%LOCALAPPDATA%\Programs`，无需管理员权限）
- [x] 自动更新机制（HTTPS 清单 + 通道过滤 + SHA-256 / Authenticode 校验 + 缓存安装包回滚）
- [x] CI 已配置 clang-format、MSVC 原生层编译和 CTest
- [x] CI 构建 WinUI 外壳（Release）并归档可运行产物（安装包、便携 zip、`latest.json`、`SHA256SUMS.txt`）
- [x] 崩溃转储（minidump + 文本摘要）与诊断日志打包入口

细节：[17-delivery-and-settings.md](../features/17-delivery-and-settings.md)
