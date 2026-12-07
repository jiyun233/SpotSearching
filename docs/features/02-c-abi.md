# F09 C ABI 与 RAII 封装

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f09-c-abi-与-raii-封装-x)

## 目标

让 C17 核心成为唯一的事实来源，同时让 C++ 侧永远不直接裸操作句柄、不泄露内存、不传播异常。

## 头文件分布

```
core/include/spot/common/    status.h  str.h  utf8.h  log.h
core/include/spot/search/    matcher.h result.h scorer.h engine.h
core/include/spot/cache/     query_cache.h
core/include/spot/scheduler/ thread_pool.h
core/include/spot/config/    config.h
core/cpp/include/spot/core/  interop.hpp   （唯一的 C++ 入口）
```

## 规则

| 项 | 约定 |
| --- | --- |
| 句柄 | `spot_fast_engine*`、`spot_query_cache*`、`spot_thread_pool*`、`spot_cancel_source*` 全部 opaque |
| 失败 | 返回 `spot_status`；`SPOT_OK` 之外均为失败，禁止用返回值兼作数据 |
| 字符串 | `spot_str{data,len}`，UTF-8，借用且不保证 `'\0'` |
| 所有权 | 产出方持有：引擎条目 → 调用方；缓存/配置 → 自身；结果列表只拥有数组 |
| 异常 | 不允许穿过 C 边界；`interop.hpp` 全部 `noexcept` |
| 结构体 | 主程序内部可改；对外（插件）只允许尾部追加并靠版本号区分 |

## interop.hpp 类型

| 类型 | 包装 | 关键方法 |
| --- | --- | --- |
| `Engine` | `spot_fast_engine` | `add` / `remove` / `size` / `search` |
| `QueryCache` | `spot_query_cache` | `record` / `lookup` / `size` |
| `Config` | `spot_config` | `load` / `save` / `get` |
| `ThreadPool` | `spot_thread_pool` | `submit` / `pending` / `cancel_pending` |
| `CancelSource` | `spot_cancel_source` | 引用计数可拷贝；`cancel` / `cancelled` |
| `ResultList` | `spot_result_list` | 可移动；`sort` / `dedup` / `truncate` |

`View(std::string_view)` / `View(spot_str)` 是两个方向的零拷贝视图转换。

## 错误码

`SPOT_OK`、`INVALID_ARGUMENT`、`OUT_OF_MEMORY`、`NOT_FOUND`、`ALREADY_EXISTS`、
`BUFFER_TOO_SMALL`、`IO`、`PARSE`、`CANCELLED`、`UNSUPPORTED`、`INTERNAL`。

- `spot_status_name()` 返回固定英文机器名，仅用于日志/测试，禁止直接展示。
- UI 展示需要"错误码 → resw key"映射（F20 建立）。

## 新增一个 C API 的完整步骤

1. `core/include/spot/<域>/<头文件>.h` 声明（include guard + `extern "C"`）
2. `core/src/<域>/<实现>.c` 实现（C17，禁用 C++ 特性）
3. `core/cpp/include/spot/core/interop.hpp` 加 RAII 封装（`noexcept`）
4. `tests/core/` 加行为测试
5. 若涉及线程，明确取消点与内存所有权，写入 `boundaries.md`

## 验证

- `tests/core/test_*.cpp` 通过 C 接口断言行为，不依赖内部结构。
- 编译期约束：`core` 目标不链接任何 C++ 运行库。
