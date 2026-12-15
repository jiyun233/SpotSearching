# 技术实现边界

本文档定义 SpotSearching 的**实现边界**：哪些代码允许做什么、模块之间如何依赖、
跨语言边界如何传递数据、哪些决策被显式推迟。它约束实现方式，不描述功能需求。

适用范围：`core/`、`platform/`、`services/`、`ui/`、`apps/` 以及构建系统。
修订本文档等同于修改架构决策，需与 `AGENTS.md` 第 2 节同步。

---

## 1. 分层与依赖方向

```text
apps/launcher (WinUI 3 exe)
        │  可依赖
        ▼
ui/ (spot_ui)  ──────────────►  services/ (spot_services)
        │                              │
        │                              ▼
        │                        platform/windows (spot_platform)
        │                              │
        ▼                              ▼
                    core/ (spot_core)
```

允许的边（CMake 实际依赖）：

| 目标 | 允许依赖 | 说明 |
| --- | --- | --- |
| `spot_core` | libc、kernel32、yyjson（私有） | 不含 C++ |
| `spot_core_cpp` | `spot_core`（INTERFACE） | 只有 RAII 封装 |
| `spot_platform` | `spot_core_cpp`、spdlog（私有）、shell32/ole32 | 唯一允许宽窄字符串转换与 WinRT 的地方 |
| `spot_services` | `spot_core_cpp`、`spot_platform`、yyjson（私有） | 不得反向依赖 `spot_ui` |
| `spot_ui` | `spot_services`、`spot_platform` | 不含 WinRT/XAML 类型 |
| `apps/launcher` | 以上全部 | 唯一持有 XAML 与窗口 |

禁止的边：

- `core → 任何上层`（包括 `spot_platform`）
- `core → WinRT / WinUI / COM / spdlog / C++ 运行时`
- `services → ui`、`platform → services`
- 任何模块直接 `#include` 其他模块的 `src/` 私有头文件

若某能力需要向上暴露，必须在**下层定义接口**、上层实现（例如 `DeepSearchSource` 定义在 services）。

---

## 2. 语言边界（C17 侧允许清单）

`core/` 中允许：

- C17 标准库：`stdint.h`、`stddef.h`、`stdlib.h`、`string.h`、`stdio.h`、`stdarg.h`
- Win32 基础原语：`CreateThread`/`WaitForSingleObject`、`SRWLOCK`、`CONDITION_VARIABLE`、
  `Interlocked*`、`MultiByteToWideChar`/`WideCharToMultiByte`、`_wfopen`
- 数学与字符处理自行实现（见 `core/src/common/utf8.c`）

`core/` 中禁止：

- 任何 C++ 头文件或特性（`<string>`、`<vector>`、异常、RTTI、模板）
- WinRT/COM/WinUI、`windowsapp.lib`、XAML
- 第三方日志、JSON 之外的运行时依赖
- 依赖当前 UI 语言或系统区域设置的逻辑（`setlocale`、`LCMapString` 等）

判定标准：`core` 必须能在没有 C++ 运行时的环境下编译（当前由 `spot_core` 的 CMake 定义保证）。

---

## 3. C ABI 边界

### 3.1 句柄与所有权

- 所有跨边界对象都是 **opaque 句柄**（`spot_fast_engine*`、`spot_query_cache*`、`spot_thread_pool*`）。
  上层不得解引用其定义，只能通过 `spot_*` 函数操作。
- 创建/销毁必须成对：`*_create` ↔ `*_destroy`；C++ 侧统一通过 `interop.hpp` 的 RAII 类型持有。

### 3.2 字符串

- 统一 UTF-8 字节序列，类型 `spot_str { const char* data; size_t len; }`。
- **借用语义**：`spot_str` 不拥有内存，也不保证 `'\0'` 结尾。
- 所有权方：引擎条目、缓存记录、配置对象。上层不得 `free`，也不得让结果列表活得比产出方更久。
- 需要长期持有（如跨线程、跨批次）时必须复制（`spot_str_dup` 或转 `std::string`）。

### 3.3 错误与异常

- 跨边界只用 `spot_status`；`SPOT_OK` 之外均为失败。
- 新增错误码必须同时更新：`spot_status_name`、UI 的错误文案映射（`core 错误码 → resw key`）。
- **不允许任何 C++ 异常穿过 C 边界**；在调用 `spot_*` 的 C++ 包装层必须保持 `noexcept`。

### 3.4 结构体演进

- 主程序内部结构（`spot_item`、`spot_result`、`spot_config`）可以在同一版本内调整，
  但必须同步所有使用点与测试。
- 一旦对外开放（插件 ABI），结构体只允许在尾部追加字段，并靠版本号区分；
  插件 ABI 与主程序 ABI 版本不同时拒绝加载。

---

## 4. 内存与生命周期

- **谁分配谁释放**。缓存条目与配置中的字符串由缓存/配置对象持有，引擎条目由调用方持有。
- `spot_result` 中的三个字符串字段全部是借用，`spot_result_list` 只拥有 `items` 数组本身。
- `LauncherViewModel` 依赖 `shared_ptr` 所有权（`Create()` 工厂），异步回调通过 `weak_ptr` 观察；
  禁止栈上构造后调用 `OnQueryChanged`（回调会失效）。
- `SearchCoordinator` 不拥有引擎与缓存，调用方必须保证它们比 coordinator 活得久；
  线程池由 `shared_ptr` 共享，销毁顺序必须是：coordinator → 线程池 → 引擎/缓存。
- 应用退出时由 `AppServices::Teardown()` 显式析构，避免静态对象在日志关闭后继续写日志。

---

## 5. 线程边界

- **UI 线程不执行任何可能阻塞的工作**：搜索、索引、AI、网络全部在 worker 上。
- `SearchCoordinator::Submit` 只允许单一线程调用（UI 线程）；`sink` 可能在 worker 线程触发，
  UI 层必须通过 `DispatcherQueue.TryEnqueue` 切回 UI 线程后再触碰 XAML。
- 搜索线程池固定大小（当前 2 个 worker，队列 64），**不为每次键盘输入创建线程**。
- Shell 图标提取使用独立固定池（2 worker），后台加载与待 UI 回填的任务合计最多 2 个；
  只跨线程传递自有像素，XAML 对象在 UI 线程创建，缓存上限 256 项。
- 队列满时 `spot_thread_pool_submit` 返回 `SPOT_ERR_BUFFER_TOO_SMALL`，
  `SearchCoordinator` 记录警告并返回 0，禁止在 UI 线程内联搜索。
  每个 coordinator 最多排一个 worker 回调，尚未开始的查询由新查询替换。
  仅显式传入空线程池的测试/无 UI 调用方使用同步模式。
- 取消语义：
  - 每次 `Submit` 都会取消上一次查询的 `CancelSource`；
  - 任务在出队时以及执行过程中都必须检查取消；
  - `Query ID` 标识结果所属查询；取消与代次校验共同决定有效性，旧批次必须被上层丢弃。
  - ViewModel 的输入/重置代次阻止已在途回调回填旧查询；UI 刷新合并后读取最新快照。
- coordinator 析构必须等待其已提交的回调结束；调度回调不交给线程池跳过，确保取消后也完成清理。
- 已退出/关闭后的提交返回 `SPOT_ERR_CANCELLED`；`Submit` 在 coordinator 关闭后返回 `0`。

---

## 6. 存储边界（SQLite，P5 落地）

已确认策略：**WAL + 单写线程 + 每线程读连接**。

- 写操作只允许通过索引模块的写线程串行执行，任何其他模块不得直接 `INSERT/UPDATE`。
- 每个读线程持有自己的连接；不得跨线程共享 `sqlite3*`。
  （落地形态：`core/src/index/index.c` 用一个写连接 + 读连接空闲池，池里的连接同一时刻只借给一个线程。）
- 必须设置 `busy_timeout`，并处理 `SQLITE_BUSY`（退避重试，不静默失败）。
- FTS5 只用于 L2 全文检索；元数据与 FTS 表在同一事务内更新，避免索引与元数据不一致。
- schema 版本记录在专用表中；迁移脚本随版本号递增，禁止破坏性降级。
- 数据库中不保存任何用户可见文案、本地化字符串或 UI 状态。

---

## 7. 配置与密钥

- 配置文件为 JSON，位置由 `platform::AppPaths::ConfigFile()` 决定，业务代码不得自行拼路径。
- 配置模型只存原始值：语言、主题、快捷键、AI 端点等，**不存本地化文案**。
- 未知字段必须被忽略（向前兼容）；越界值必须被钳制（见 `spot_config_load_json`）。
- 语义错误（如目录不存在）不在 core 中校验，由服务/UI 层判断。
- **API Key 等敏感信息禁止明文写入 JSON**：必须使用 Windows Credential Manager 或 DPAPI，
  该实现属于 P9，在此之前不得提供"把 key 写进配置"的通路。
- 应用配置保存经由 `ConfigurationManager`，先写同目录临时文件并刷盘，再原子替换当前配置。失败时保留原配置。

---

## 8. 国际化边界

- core 只返回错误码与固定 ASCII 标记（如 `"scanning"`、`"system"`），**永不返回本地化文本**。
- 所有 UI 文案位于 `apps/launcher/Strings/<locale>/Resources.resw`；
  `ui` 层通过注入的 `Strings::Lookup` 获取，缺失时回退为 key。
- 句子只能用 `Strings::Format` 的 `{0}` 占位符组装，禁止在调用点拼接句子。
- 首批语言 `zh-CN` / `en-US`；缺失资源回退 `en-US`；默认跟随系统语言，用户设置优先。
- 搜索算法不得依赖 UI 语言；大小写折叠由 core 内置 Unicode 简单折叠表完成（不依赖系统区域设置），重音/排序规范化由索引侧在写入前完成；拼音/首字母由 core 匹配器按内置 Unihan 音节表处理。

---

## 9. AI 边界

- AI 是可选扩展：未启用时不初始化 Provider、不加载模型、不发起任何请求。
- 本地模型以**独立子进程**（llama.cpp sidecar）运行，主进程不链接 llama.cpp；
  模型崩溃或卡死必须能被主进程杀掉并恢复，且不影响普通搜索。
- **sidecar 通信协议（P10 前已定）**：HTTP/1.1 + OpenAI 兼容端点（`/health`、`/v1/chat/completions`、
  `/v1/embeddings`），只监听回环地址，不走系统代理；云端 Provider 与本地 sidecar 共用同一个
  `OpenAiCompatibleProvider` 实现，区别只在 `base_url` 与是否携带凭据。
- sidecar 生命周期：首次使用按需启动 → 等待 `/health` 就绪 → 空闲超时卸载 → 崩溃后回收并按退避自动重启，
  重启次数有上限；加载状态只用固定 ASCII 标记（`stopped` / `starting` / `ready` / `failed`）。
- HTTP 只在 `platform/windows` 实现（WinHTTP）；取消通过关闭会话句柄中断同步请求，
  传输失败与超时统一映射为 `SPOT_ERR_IO`，不新增 core 错误码。
- Provider 能力必须逐项声明（`Chat` / `Embedding` / `Reranking` / `QueryUnderstanding`），
  不得假设单一模型支持全部能力。
- 凭据只存 Windows 凭据管理器（`CRED_TYPE_GENERIC`，目标名以 `SpotSearching/` 开头），禁止明文写入 JSON。
- 任何本地文件内容上传到云端 Provider 前必须获得用户显式授权（逐目录授权列表，见 9.2）。
- AI 请求必须有超时与取消；AI 失败不得改变普通搜索的结果集合；
  Provider 抛出的异常必须在 `AiService` 内转成 `SPOT_ERR_INTERNAL`，不得向外传播。
- AI 任务的线程/进程资源与搜索线程池隔离（`AiService` 自带独立线程池）。

### 9.1 外部 LLM 与语义搜索

- 外部 LLM 只经由 `platform::HttpClient` 出站；请求格式差异收敛在 `services/llm_format`，
  业务层只使用 `AiProvider` 接口，不感知 OpenAI / Anthropic / Gemini / Ollama 的差异。
- 语义搜索默认关闭；未开启或未取得上传授权时不得发出任何请求（`Search` 直接返回 `SPOT_ERR_UNSUPPORTED`）。
- 只发送元数据（文件名、路径、应用名与目标），**不发送文件内容**；发送前必须本地预筛候选，
  不得整份索引外发。
- 语义搜索必须由用户显式触发（查询前缀），不得在普通查询上自动调用外部模型。
- 模型返回的候选编号一律校验：越界、重复、不存在的编号直接丢弃；没有任何合法编号视为解析失败。
- 密钥只存凭据管理器，配置里只保存凭据目标名；内置预设只描述端点、默认模型与格式，不含密钥。

### 9.2 内容向量索引与结果融合（F25）

- 内容索引默认关闭；只有 `ai.contentIndex.directories` 显式列出的目录下的文本文件会被读取并
  发送给 Embedding 接口。该目录列表同时是读取范围与逐目录上传授权，目录为空时零出站请求。
- 向量文件只保存浮点向量与元数据（路径、修改时间、大小、内容哈希、模型名），不保存文件原文。
- Embedding 查询仅在启用、存在匹配模型的本地向量且 Provider 声明 `Embedding` 能力时发出；
  内容索引同步跑在独立后台线程，配置热更新与退出前必须先取消并等待在途同步。
- 本地与深度/网络结果统一按规范化 key 去重、相关性排序并保留 `source` 来源标签
  （Search Fusion）；普通搜索链路在 AI 关闭时不得因此产生任何网络调用。

### 9.3 网络搜索（F26）

- 网络搜索默认关闭；关闭时普通搜索不得产生任何网络请求。开启后才能由 `web_search` 深度源经
  `platform::HttpClient` 请求搜索源（默认 Bing RSS，仅 GET、带超时与取消）。
- 网络结果必须保留来源链接（`target`）与站点名（`subtitle`），来源固定标记 `SPOT_SOURCE_WEB`；
  UI 对网络结果明确显示「网络搜索」标识，打开链接仅允许 `http`/`https` 并交由默认浏览器。
- AI 摘要只依赖 `AiProvider` 的 `Chat` 能力：不可用、失败或解析失败时降级为标题、站点与链接，
  不得因此丢弃网络结果或影响本地搜索。

---

## 10. 索引边界

- 文件名检索采用独立的不可变内存快照：Unicode 码点倒排候选、前缀快速通道、固定容量 Top-K；
  SQLite 负责后台恢复与持久化，FTS5 前缀查询不得阻挡子串/子序列结果。
- 快照按根目录分片：内容未变的分片直接复用旧对象，只重建并重写发生变化的分片。
- MFT 枚举、USN 读取、目录扫描及变化通知均在 platform/windows；服务层负责范围、生命周期与快照发布。
  core 只处理 UTF-8 元数据、匹配、评分、持久化，不持有卷句柄。
- 索引使用独立固定后台线程，不占搜索/图标池；查询持有快照，不等待扫描或持久化。
- NTFS 卷访问仅在已有权限时启用，不提权 UI、不自动安装服务；普通权限采用目录采集。
  独立特权服务作为可选部署模块，启用前须通过受限命名管道与逐用户范围校验。
- 快照按目录父子关系存储名称，完整路径仅为获选结果展开；文件结果按规范化路径生成公共稳定 ID。
- 收集变更后合并批次，在后台构造并原子发布新快照；目录事件溢出、USN 日志失效必须重新同步。
- 历史记录与 L0 缓存各自使用独立 SQLite 文件，不与 L2 索引库混用。

- 默认索引目录：Desktop / Documents / Downloads / Pictures / Videos，加用户自定义目录。
- **启动阶段不扫描全盘**；索引任务在后台增量执行，支持暂停/恢复/取消。
- 文件来源去重依赖统一规则：路径规范化（大小写、分隔符、末尾斜杠）后再生成稳定 id；
  同一文件来自 Windows Search 与自建索引时只保留一条。
- P5 只索引元数据（路径、名称、大小、修改时间、类型）；内容索引属于 P11，需单独开关。
- 索引状态对外只用固定 ASCII 标记（`idle` / `scanning` / `paused` / `error`）。

---

## 11. 插件边界

- 插件只通过 C ABI 与宿主交互：无 C++ 对象、无 STL 容器、无异常、无内部结构体指针。
- 加载时必须校验 `kPluginAbiVersion`，不匹配直接拒绝，不做兼容层。
- 插件必须声明能力位（`PluginCapability`），宿主按能力授权，不授予未声明的能力。
- 插件不得访问其他模块的内部数据结构，也不得直接操作数据库。
- 隔离方案已定（F27）：**独立进程托管**。主进程不加载插件 DLL；每个插件由单独的
  `spot_plugin_worker.exe` 子进程加载并执行（受限搜索标志），宿主与工作进程只通过匿名管道上的私有帧协议交互。
  插件在加载/初始化/搜索/关闭任一阶段崩溃只会终止该工作进程；宿主检测到管道关闭、进程退出或超时后
  记录退出码、隔离并禁用该插件，不传播到搜索/UI；失败插件拒绝再次启用。工作进程需与主程序同目录，
  或通过 `SPOT_PLUGIN_WORKER` 指定。该方案不限制插件以用户权限访问文件/网络，也不提供签名校验，
  因此插件仍视为可信扩展。
- 插件默认不启用；启用状态持久化到配置 `plugins.enabled`，仅在存在已启用插件时才注册 L3 源。

---

## 12. 构建边界

- **CMake 拥有原生代码**：`spot_core`、`spot_core_cpp`、`spot_platform`、`spot_services`、`spot_ui`、测试。
- **MSBuild 拥有 XAML 外壳**：`apps/launcher/SpotSearching.vcxproj` 只编译 App/窗口/服务装配，
  不重复编译上述静态库的源码。
- 产物路径是契约：`out/build/<preset>/lib/*.lib`（`debug` / `release` / `relwithdebinfo`），
  与 `out/vcpkg_installed/x64-windows/{include,lib}`。`.vcxproj` 通过 `SpotNativeLibDir` 引用，
  改动任一约定必须同时改两处。
- 不尝试把 XAML 编译迁移到 CMake；不使用 CMake 生成 `.vcxproj`。
- XAML 采用**运行时载入**：`.xaml` 只是布局源，构建后复制到 `apps/launcher/x64/<Configuration>/xaml/`，
  启动时由 `XamlReader::Load` 解析；不登记为 `Page`/`ApplicationDefinition`，不启用 XAML 编译器。
  原因：XAML 代码生成要求 `ApplicationType=Windows Store`，进而在纯 Build Tools 下引发 UAP 版
  NuGet 资产要求，与 NuGet 固定写入的 `native` 资产冲突。
- 因此布局文件里不得出现 `x:Class` 与事件属性：事件一律在窗口类的构造函数里用 C++ 绑定，
  控件通过 `x:Name` + `FindName` 取回。缺少命名元素视为布局与代码不同步，启动期直接报错。
- 所有 XAML 必须位于 exe 项目目录内（`apps/launcher/xaml/`），保证复制路径与项目相对路径一致。
- 不再要求「Windows 应用程序开发」工作负载；`SpotSearching.pri` 由 WindowsAppSDK 的 MrtCore 目标生成。
- 外壳**不启用预编译头**：公共前置头是 `shell_common.h`。WinUI 投影会让 PCH 涨到 ~1 GB，
  且 MSBuild 下 pch.cpp 与普通编译单元的宏表不一致会触发 C1853（cl 长时间无输出）。
- 外壳的 Debug 配置必须链接 vcpkg `debug\lib`（`spdlogd.lib`/`fmtd.lib`）并复制 `debug\bin` 的 DLL；
  混用 Release 版会同时存在两套 CRT 堆，启动期报 `0xC0000374`。
- `App` 必须实现 `IXamlMetadataProvider`（委托 `XamlControlsXamlMetaDataProvider`），
  且主题字典只能在应用初始化完成后合并：缺失或时机错误都会让 `XamlControlsResources` 失败。
- 依赖固定走 vcpkg manifest；禁止手工拷贝第三方源码到 `third_party/`。

### 质量门禁

- 编译基线 `/W4`（GCC 下 `-Wall -Wextra -Wpedantic`），CI 以警告即错误运行；本地默认不阻断。
- 格式由 `.clang-format` 唯一决定；`.clang-tidy` 的告警必须修复或显式豁免并注明原因。
- `scripts/check.ps1` 与 CI 的 `format` / `windows` job 任一失败，视为改动不可合并。
- 禁止用 `#pragma warning(disable)` 或局部关检查绕过门禁；确需抑制时在评审中说明。

---

## 13. 性能边界（可验证的承诺，不虚构数字）

- 启动时：不加载模型、不全盘扫描、不做同步磁盘遍历。
- 输入到 L0/L1 出结果之间不得有阻塞调用；L1 允许线性扫描内存索引，
  条目规模上限在 P3/P5 用实测数据校准（超过阈值时再引入倒排/前缀索引）。
- 普通搜索路径上不允许出现网络、AI、插件调用。
- 长时间运行需保持稳定：缓存有容量上限并可按时间剪枝；线程池有界；日志有轮转。

---

## 14. 明确推迟的决策

| 项 | 现状 | 触发阶段 | 备注 |
| --- | --- | --- | --- |
| llama.cpp 通信协议（HTTP / stdio JSON） | 已定：HTTP/1.1 + OpenAI 兼容端点，仅回环 | P10 | 主进程不链接 llama.cpp；见第 9 节 |
| SQLite schema 与迁移细节 | schema 版本 2 已实现（`items` + `items_fts` + `meta`），v1→v2 迁移脚本已落地；未来版本拒绝打开 | F18 | 见 [features/14](../features/14-indexing-and-apps.md#f17-l2-索引实现已落地) |
| 文件变化监控（ReadDirectoryChangesW / USN Journal） | 双路径已实现并实测；跨重启 USN 检查点已实现 | P5 | 特权 NTFS 已在管理员宿主验证 |
| 文件内容索引范围与提取器 | 已定（F25）：默认关闭；显式授权目录内纯文本，UTF-8 分块，单文件 32 KiB 上限 | P11 | 见 [features/15](../features/15-ai.md) |
| 向量索引实现 | 已定（F25）：版本化本地二进制向量文件 + 内存余弦检索，暂不做 ANN | P11 | 格式见 `vector_index.h` |
| 插件权限与沙箱 | 已定（F27）：独立工作进程（一插件一进程）+ 管道帧协议；仅授予声明且支持的 SearchSource 能力；默认不启用 | P13 | 不限制文件/网络权限与签名，见第 11 节 |
| 自动更新与安装包 | 未定 | P14 | 影响 unpackaged 分发方式 |
| 交付 CI | 原生层构建、测试与格式检查已配置 | P14 | 补 WinUI 外壳构建与产物归档 |
| vcpkg `builtin-baseline` | 未固定（manifest 无 baseline） | 首次 bootstrap 后 | 用 `vcpkg x-update-baseline` 写入 |
| 错误码 → 资源键映射表 | 已建立（`spot_status` 全覆盖，有测试） | P6 | `ui/strings` 的 `StatusResourceKey` |

---

## 15. 非目标

- 跨平台（macOS/Linux）：所有实现按 Windows 原生设计，不引入抽象层换取可移植性。
- 进程内 AI 推理：本地模型一律以子进程运行。
- 插件任意内存访问：插件只能通过声明式 ABI 交互。
- 在 Windows 10 1809 以下运行：低版本系统不做降级适配。
- 用脚本语言承载业务逻辑：不引入 .NET/C#/JS 运行时作为搜索或索引的实现语言。
