# F27 插件宿主

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f27-插件宿主-)

## 现状

- SDK 头文件：`plugins/sdk/include/spot/plugin/plugin_api.h`（纯 C，独立于宿主内部头文件）
  - `SPOT_PLUGIN_ABI_VERSION = 1`
  - 入口符号固定 `spot_plugin_entry(uint32_t host_abi_version)`，双向校验 ABI 版本
  - `spot_plugin_metadata`：`struct_size`、`abi_version`、`id`、`name`、`version`、`capabilities`
  - `spot_plugin_export`：`get_metadata` / `initialize` / `shutdown` / `search` 函数指针
  - `spot_plugin_host_api`：`granted_capabilities`、`log`、`emit_result`
  - 能力位：`SearchSource` / `FileType` / `Command` / `AiProvider` / `UiExtension`
- 宿主实现：`services/src/plugin_host.cpp` + 私有协议头 `services/include/spot/services/plugin_worker_protocol.h`
- 工作进程：`plugins/worker/plugin_worker_main.cpp`，CMake 目标 `spot_plugin_worker`
  （产物 `out/build/<preset>/bin/spot_plugin_worker.exe`）
- 示例插件：`plugins/examples/hello-source/hello_source.c`，CMake 目标 `spot_plugin_hello`
  （产物 `out/build/<preset>/plugins/spot_plugin_hello.dll`，复制到插件目录即可在设置页启用）

## 隔离与安全模型（已定案）

**独立进程托管（每个插件 DLL 一个工作进程）**：

| 项 | 实现 |
| --- | --- |
| 进程模型 | 主进程不加载任何插件 DLL；每个插件由独立子进程 `spot_plugin_worker.exe` 加载并执行，仅已发现/启用的插件保持工作进程存活 |
| 工作进程查找 | 环境变量 `SPOT_PLUGIN_WORKER` > 主程序同目录 > PATH；构建脚本 `build.ps1` 会把 `spot_plugin_worker.exe` 复制到 WinUI 外壳输出目录 |
| 加载 | 工作进程内用 `LoadLibraryExW` + `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR \| LOAD_LIBRARY_SEARCH_DEFAULT_DIRS` 仅加载宿主传入的单个插件 DLL；工作进程 stdout/stderr 重定向到 NUL，插件打印不污染协议管道 |
| ABI 校验 | 宿主传入 `host_abi_version`；插件入口返回 `NULL` 或导出表/元数据 `abi_version` 不等于 `kPluginAbiVersion` 一律拒绝并记日志，不做兼容层 |
| 结构校验 | `struct_size` 下界检查、id 字符集 `[A-Za-z0-9._-]`、重复 id 跳过、未知能力位拒绝、声明 `SearchSource` 必须有 `search` |
| 能力授权 | 宿主当前只实现 `SearchSource`；启用时 `granted_capabilities = declared & 宿主支持位`；未声明 `SearchSource` 的插件启用返回 `SPOT_ERR_UNSUPPORTED`；工作进程内 `emit_result` 校验授予位与单次调用上限，未授权一律返回 0 |
| IPC 协议 | 匿名管道上的私有帧协议：`FrameHeader{type,size}` + 负载；宿主下发 `Init / Search / Shutdown / Quit`，工作进程上报 `Hello / Log / InitResult / SearchResult / ShutdownResult / Error`；单帧 16 MiB、字符串 1 MiB 上限 |
| 崩溃隔离 | 插件在 `entry` / `get_metadata` / `initialize` / `search` / `shutdown` 任一阶段崩溃（访问冲突、非法指令、`ExitProcess` 等）只会终止该插件的工作进程；宿主轮询管道并检测进程退出，读取失败或调用超时后记录退出码、隔离并禁用该插件、终止工作进程；其他插件进程与本地搜索继续工作；失败插件拒绝再次启用 |
| 数据边界 | 插件只看到 `spot_plugin_host_api` 函数指针与 POD 结构；不能接触主进程的 SQLite、索引、配置或 UI 对象 |
| 搜索回填 | `search` 由 `PluginSearchSource`（L3 深度源 `plugins`）调用；工作进程回传结果后宿主二次校验并映射为 `SPOT_SOURCE_PLUGIN`、目标规范化路径 ID、目标/标题/副标题做长度上限截断；插件返回非零或崩溃时丢弃本批，不影响其他插件与本地结果 |
| 超时与取消 | 搜索期间宿主轮询管道并响应取消：取消时终止该插件工作进程并返回取消，不标记失败，下次搜索按需重建进程；初始化/搜索超过超时（10s/15s）视为故障并隔离禁用 |
| 已知边界 | 独立进程隔离崩溃与强杀，但插件仍以当前用户权限运行，不限制其文件/网络访问，也不提供签名校验；插件应视为可信扩展 |

## 宿主接口与生命周期

- `PluginHost`：`Scan(directory)` / `Enable(id)` / `Disable(id)` / `Discovered()` / `IsEnabled(id)` /
  `HasEnabledPlugins()` / `Search(...)`；`CreatePluginHost()` 不执行 I/O，直到 `Scan` 被调用。
- 插件默认全部禁用；启用状态持久化到 `plugins.enabled`（插件 id 列表），重启后恢复。
- `AppServices` 启动时先检查插件目录：目录缺失或没有任何 `.dll` 时**不创建宿主、不启动工作进程、不注册 L3 源**
  （空目录零开销）；有插件时扫描、按配置启用并仅在存在启用插件时注册 `PluginSearchSource`。
- 设置页「插件」分区：列出已发现插件元数据（名称/版本/id），支持启用、禁用、重新扫描插件目录，
  保留打开目录与文件刷新功能。
- 插件 DLL 在工作进程退出时由系统统一卸载；正常禁用先下发 `shutdown` 再 `Quit`，崩溃则直接终止工作进程后清理句柄。
- 工作进程需要与主程序（或测试可执行文件）同目录，或通过 `SPOT_PLUGIN_WORKER` 指定完整路径。

## 示例插件（hello-source）

- 只包含 C 标准库与 SDK 头文件；声明 `SPOT_PLUGIN_CAP_SEARCH_SOURCE`。
- `initialize` 校验 `host_api` 的 `struct_size`、`abi_version` 与回调后保存上下文并写日志。
- `search` 通过 `emit_result` 上报 `Hello: <query>` 结果（`SPOT_PLUGIN_KIND_WEB`，score 650）。
- `shutdown` 写日志并清空上下文。

## 演示插件（demo-calculator）

- 目标 `spot_plugin_demo_calculator`（`plugins/examples/demo-calculator/demo_calculator.c`），
  纯 C、只依赖 SDK 头文件与 C 标准库。
- 输入 `= 12*3+5` 或 `calc (2+3)*4` 时计算四则运算（支持括号、负号与小数），
  返回一条 `COMMAND` 结果：标题为 `表达式 = 结果`，副标题标注「演示插件 · 计算器」，
  target 为 `calc.exe`，回车即可打开系统计算器。中文输入法的全角 `＝`、`＋`、`（` 等
  会先折叠成半角再解析。
- 没有 `=` / `calc` 前缀时立即返回 0，不做 I/O；只声明 `SearchSource` 能力。
- 插件源以 `run_first` 注册，先于 Windows Search 与网络搜索执行，`=` / `calc` 结果立即返回；
  网络搜索同时跳过这类本地命令查询，不发出请求。
- 构建后产物为 `out/build/<preset>/plugins/spot_plugin_demo_calculator.dll`，
  复制到 `%LOCALAPPDATA%\SpotSearching\plugins`，在设置 → 插件中重新扫描并启用即可。

## 验收标准

- [x] ABI 版本不匹配的插件被拒绝且给出明确日志
- [x] 插件崩溃不影响搜索与 UI（独立工作进程崩溃被宿主检测、隔离并自动禁用该插件）
- [x] 未在 `PluginHost` 声明的能力调用被拒绝（未声明 `SearchSource` 的插件启用被拒绝，`emit_result` 二次校验授予位）
- [x] 插件目录为空时启动零开销
