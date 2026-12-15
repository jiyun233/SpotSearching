# F11 平台层

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f11-平台层-x)

## 组成

| 文件 | 职责 |
| --- | --- |
| `platform/windows/include/spot/platform/paths.h` | `AppPaths`，唯一允许拼接应用目录的地方 |
| `.../utf.h` | UTF-8 ↔ UTF-16，唯一允许做宽窄转换的地方 |
| `.../logging.h` | spdlog 初始化与关闭 |
| `.../shell.h` | `ShellExecuteW` 打开路径/URL |

## AppPaths

```
%LOCALAPPDATA%\SpotSearching\
├─ config\settings.json
├─ data\spotsearching.db        （F17 使用）
├─ cache\
├─ logs\spotsearching.log
├─ models\                     （F24 使用）
├─ plugins\                    （F27 使用）
├─ crashes\                    （F28 崩溃转储）
├─ update\cache\               （F28 更新缓存与回滚安装包）
└─ diagnostics\                （F28 诊断包）
```

- `Resolve()` 用 `SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE)`。
- `EnsureDirectories()` 幂等创建全部子目录，失败返回 false（调用方记日志，不阻断启动）。
- 业务模块只允许通过 `AppPaths` 取路径，禁止自行拼 `%LOCALAPPDATA%`。

## 日志桥接

```
core/任意模块 ──SPOT_LOG_*──► spot_log_set_sink(CoreLogSink) ──► spdlog::rotating_logger_mt
                                                                 (5MB × 3, 毫秒时间戳, 线程号)
```

- 全仓库只有 `logging.cpp` 允许 `#include <spdlog/...>`。
- 构造失败（目录不可写）时 drop 日志而不是阻断启动。
- 级别随配置（当前启动时固定 INFO，读取配置后的动态调整属于 F21）。

## UTF 转换

`MultiByteToWideChar` / `WideCharToMultiByte`，显式长度，不依赖 `'\0'`；
空串或超 `INT_MAX` 直接返回空，避免整型溢出。

## Shell

`OpenWithShell` 返回 `ShellExecuteW > 32`；失败由调用方记日志并提示，不抛出。

## 待办

- 全局快捷键注册（F15）：需要消息窗口或窗口子类化 + `RegisterHotKey`。
- 图标提取（F16）：`IShellItemImageFactory` + 缓存目录。
- 单实例激活（F15）：枚举顶层窗口 + `SetForegroundWindow`（需处理前台锁失败）。
