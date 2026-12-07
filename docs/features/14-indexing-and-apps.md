# F16/F17/F18/F19 索引与应用发现

**状态**：未开始（当前 L1 索引为空） · 对应清单：[todolist](../planning/todolist.md#f16-应用发现与-l1-填充-)

## 现状

- `AppServices` 启动后 L1 引擎条目数为 0，Launcher 只能命中 L0 缓存。
- `services/include/spot/services/index_coordinator.h` 已固定接口形状，无实现。
- `vcpkg.json` 已声明 sqlite3，CMake 尚未链接。

## 目标数据流

```
应用发现（F16）┐
文件扫描（F18）├─► 规范化（路径/大小写/去重 key）─► SQLite（F17）
Windows Search（F19）┘                                   │
                                                         ├─► FTS5 查询 → L2 批次
                                                         └─► 热条目回填 L1 内存索引
```

## F16 应用发现要点

| 项 | 方案 |
| --- | --- |
| 开始菜单 | 扫描 `%ProgramData%` / `%APPDATA%` 下 `Start Menu\Programs` 的 `.lnk`（`IShellLink` + `IPersistFile`） |
| App Paths | `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths` |
| UWP | 后续通过 `PackageManager` 或 `shell:AppsFolder` 枚举，需与 Win32 去重 |
| 图标 | `IShellItemImageFactory::GetImage`，缓存到 `AppPaths::cache_dir` |
| 时机 | 启动后异步填充，不阻塞首帧；完成后批量 `spot_fast_engine_add` |
| id | 由规范化目标路径哈希生成，保证重启后稳定 |

## F17 SQLite 要点

- 已确认：WAL + 单写线程 + 每线程读连接；不得跨线程共享 `sqlite3*`。
- 表：`files(path, name, size, mtime, kind, ...)`、`files_fts`（FTS5）、`schema_version`、
  后续 `query_history` / `launch_history`（F21）。
- 路径规范化是去重的前提：统一分隔符、去尾部斜杠、大小写按卷决定（NTFS 不区分）。
- 写入批量提交（例如每 500 条或 200ms），避免每条一个事务。
- 索引任务复用 F07 线程池，支持暂停/恢复/取消。

## F18 监控选型（待实测）

| 方案 | 优点 | 风险 |
| --- | --- | --- |
| `ReadDirectoryChangesW` | 精确、API 简单 | 句柄多、缓冲区溢出需全量重扫 |
| USN Journal | 覆盖全卷、适合大目录 | 需要卷句柄与管理员权限边界，实现复杂 |

决定前先测量目标目录规模与变更频率，写入 `boundaries.md` 的"推迟决策"表。

## F19 Windows Search

- 选型未定：OLE DB Provider（`Search.CollatorDSO`）vs `Windows.Storage.Search`。
- 只作为 **L3 深搜**接入，失败静默降级，不影响普通搜索。
- 结果与自建索引按规范化路径合并，保留信息更全的一条。

## 验收标准

- [ ] 冷启动 3 秒内可搜到常用应用（不等待索引完成）
- [ ] 无网络、无 AI 时普通搜索完全可用
- [ ] 索引暂停/恢复后数据一致，无重复条目
- [ ] 索引状态在管理窗口可见（idle/scanning/paused/error）
