# F16/F17/F18/F19 索引与应用发现

**状态**：F16、F17、F19 已落地 · F18 除特权卷实测外已落地
对应清单：[todolist](../planning/todolist.md#f16-应用发现与-l1-填充-) ·
[F17](../planning/todolist.md#f17-sqlite-索引层-x)

## 现状

- `AppServices` 启动后在线程池里跑应用发现，结果同时灌入 L1 引擎与 L2 索引；实测本机 205 项 / 70 ms。
- 发现结果只来自开始菜单快捷方式与注册表 App Paths；UWP 应用、增量刷新未做。
- `spot::interop::Engine` 用 `std::shared_mutex` 串行化写入与查询，索引与搜索可并发。
- L2（SQLite + FTS5）schema、批量写入、前缀检索、取消均已实现，`SearchCoordinator` 会在 L1 之后补一个
  `SPOT_SOURCE_INDEX` 批次；有 L3 时最终标记延后。文件名使用 F18 专用内存索引，详见
  [原生文件搜索](18-native-file-search.md)。

## F16 实现（已落地）

| 项 | 实现 |
| --- | --- |
| 入口 | `spot::services::DiscoverInstalledApps(options)`，纯函数，不碰索引 |
| 开始菜单 | `SHGetKnownFolderPath(FOLDERID_Programs / FOLDERID_CommonPrograms)` + 递归枚举 `*.lnk` |
| App Paths | `HKLM`/`HKCU\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths`，只收存在且为 `.exe` 的值 |
| 去重 | 目标路径（大小写不敏感）→ FNV-1a 64 稳定 id；同一目标只保留第一条 |
| 标题 | 文件名去扩展名（`.lnk` / `.exe`） |
| 索引 | 后台任务里一次 `reserve` 后把字符串放进 `AppServices::index_storage_`，地址稳定后借用给 `spot_fast_engine_add` |
| 生命周期 | `index_alive_` 原子开关 + 线程池析构等待，避免 Teardown 期间任务再触碰服务 |
| 失败处理 | 注册表死路径直接跳过；索引任务提交失败只记警告，不影响启动 |

后续补齐项：UWP（`shell:AppsFolder`）、增量刷新。

## 图标（F16 已落地）

| 项 | 实现 |
| --- | --- |
| 入口 | `apps/launcher/icon_provider.h` 的 `IconProvider::Update(requests)`，UI 线程更新当前目标集合 |
| 主路径 | `SHCreateItemFromParsingName` → `IShellItemImageFactory::GetImage(SIZE{32,32}, SIIGBF_ICONONLY, &hbmp)` |
| 兜底 | `SHGetFileInfoW(SHGFI_ICON | SHGFI_SMALLICON)` + `GetIconInfo` |
| 线程 | 独立固定池 2 worker，各任务初始化 STA COM；Shell/GDI 只在 worker 执行，与搜索池隔离 |
| 转位图 | worker 内 `GetDIBits`（32bpp、顶行优先）→ 自有 BGRA 像素 → DispatcherQueue → UI 创建 `WriteableBitmap` |
| 缓存 | 路径忽略大小写，UI `ImageSource` 缓存最多 256 项（含失败结果）；命中后不再碰 Shell |
| 背压 | 提取与待回填任务合计最多 2 个，UI 回填后继续下一项；当前目标按路径去重，新集合替换排队项 |
| 生命周期 | 跨线程仅传像素/弱引用；回填按当前路径寻找控件；销毁时丢弃排队项并等待在途提取结束 |
| 失败处理 | 取不到图标时保留空 `ImageSource`，文本结果仍可选择和打开 |

## 目标数据流

```
应用发现（F16）─► 规范化路径 ID ─► SQLite/FTS5（F17）─► L2 批次
文件采集（F18）─► MFT/USN 或目录扫描/通知 ─► 分片内存快照 ─► L3 文件批次
                                                   └─► 分片 SQLite 快照缓存
Windows Search（F19）────────────────────────────► L3 补充批次
```

## F16 应用发现要点

| 来源 | 处理 |
| --- | --- |
| 开始菜单 | 递归枚举用户与公共 `Programs` 目录的 `.lnk`，读取启动信息，保留带独立参数或工作目录的快捷方式 |
| App Paths | 枚举 HKCU 与 HKLM 的 32/64 位视图，处理环境变量并排除不存在的目标 |
| 打包应用 | 从 `shell:AppsFolder` 读取可启动的打包应用、系统显示名称和 AppUserModelID，通过 Shell 提取图标并启动 |

普通应用优先保留开始菜单上的快捷方式。重复的名称保留为搜索别名，指向同一打包应用的快捷方式通过 AppUserModelID 合并。桌面目标以规范化路径计算稳定 ID，打包应用使用不区分大小写的 Shell 启动目标计算稳定 ID。

启动后由独立的低优先级线程发现应用。开始菜单变化触发短暂合并后刷新，App Paths 和 AppsFolder 每 45 秒核对一次。目录内容相同时跳过索引写入。目录变化时在后台构建 L1 快照，切换后旧快照仍可供在途查询使用。L2 在事务中删除已消失的应用，仅更新有变化的行，保留其他类型的数据。切换后清除旧 L0 命中，并重跑搜索框当前查询。

## F17 L2 索引实现（已落地）

### 文件与公开接口

| 位置 | 内容 |
| --- | --- |
| `core/include/spot/index/index.h` | `spot_index` 句柄、`spot_index_entry`、`open/close/upsert/remove/clear/count/search/schema_version` |
| `core/src/index/index.c` | SQLite + FTS5 实现（私有依赖 `unofficial::sqlite3::sqlite3`） |
| `core/cpp/include/spot/core/interop.hpp` | `spot::interop::SqliteIndex`：RAII + `shared_mutex`（写独占、查共享） |
| `services/src/search_coordinator.cpp` | `SetIndexSource()` 后先发 L1（`is_final=false`），再发 L2（`SPOT_SOURCE_INDEX`，final） |
| `apps/launcher/app_services.cpp` | 打开 `%LOCALAPPDATA%\SpotSearching\data\spotsearching.db`，应用发现结果同时写 L1 与 L2 |

### schema（版本 2，记录在 `meta.schema_version`）

```sql
meta(key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID
items(id INTEGER PRIMARY KEY, kind, title, subtitle, target, keywords, size_bytes, mtime_unix)
items_fts  USING fts5(title, subtitle, keywords, target,
                      content='items', content_rowid='id',
                      tokenize='unicode61 remove_diacritics 2')
items_after_insert / items_after_delete / items_after_update  -- 触发器维持 FTS 与元数据一致
idx_items_target ON items(target)
idx_items_kind ON items(kind)
```

- 打开时比对版本：一致直接使用；低于当前版本走**迁移脚本**逐级升级（v1→v2 追加
  `idx_items_kind`，不删除已有条目）；高于当前版本返回 `SPOT_ERR_UNSUPPORTED`，
  **不做破坏性降级**；迁移失败或版本无法识别才重建索引。
- `PRAGMA journal_mode=WAL`、`synchronous=NORMAL`、`busy_timeout=3000`。
- 实机日志确认旧库 `索引 schema 已从版本 1 迁移到 2`，二次启动不再触发迁移。

### 并发与写入

- 写连接只有一个，`SRWLOCK` 串行化，模块内部保证"只有索引模块写库"。
- 读连接按需创建，用空闲池复用（最多 2 个空闲），**同一个 `sqlite3*` 不会被两个线程同时使用**。
- `spot_index_upsert` 在单事务内批量提交。`spot_index_replace_kind` 同步指定类型的条目，包含淘汰旧行与更新变更行。

### 检索

- 查询串按空白切词，每个词写成 FTS5 前缀短语 `"token"*`，词间隐式 AND；引号在短语内加倍转义。
- 只用 `bm25(items_fts, 8, 3, 2, 1)` 排序（标题权重最高），再映射到 300–700 的匹配质量分带，
  统一走 `spot_scorer_score`（`source = SPOT_SOURCE_INDEX`），因此 L2 结果不会压过 L1 的精确/前缀命中。
- 结果 id 与 L1 共用同一套稳定 ID（应用使用 FNV-1a 64 的规范化启动目标哈希），`LauncherViewModel` 按 id 去重，
  同 id 保留分数更高的一条。
- 取消：调用前检查一次，另外注册 `sqlite3_progress_handler`（每 512 条指令）在长扫描中中断。
- 结果字符串借用索引内部的链式 arena（块之间不移动），下一次同线程查询或 `destroy` 后失效，调用方需在同一次调用内复制。

### 已知限制

- 暂停/恢复由 F18 的索引线程提供，L2 本身只支持取消。
- `unicode61` 不切分中文词，`"文件"*` 可命中以"文件"开头的词，但无法命中词中间的字。
- 文件名检索走 F18 专用内存索引，L2 负责应用条目与持久化。

## F18 原生文件索引

| 方案 | 优点 | 风险 |
| --- | --- | --- |
| `ReadDirectoryChangesW` | 精确、API 简单 | 句柄多、缓冲区溢出需全量重扫 |
| USN Journal | 覆盖全卷、适合大目录 | 需要卷句柄与管理员权限边界，实现复杂 |

已采用双采集路径，详见 [模块实施与验证](18-native-file-search.md)。目录路径已完成临时目录验证；
MFT/USN 路径已编译、解析与失效判断有测试，跨重启检查点恢复有特权令牌下才运行的用例。
独立特权索引服务已落地（`apps/index_service`），未安装时自动降级为目录采集。

## F19 Windows Search

- 选型：OLE DB Provider `Search.CollatorDSO`（`platform/windows/windows_search`），
  放弃 `Windows.Storage.Search`（无法在 worker 线程上稳定取消、无法表达 `SCOPE` 过滤）。
- 只作为 **L3 深搜**接入，失败静默降级，不影响普通搜索：
  未安装/未启用返回 `SPOT_ERR_UNSUPPORTED`，COM 或读取失败返回 `SPOT_ERR_IO`，
  coordinator 清空该批次并继续。
- 查询串先剔除 NUL、裁剪空白，再转义 LIKE 通配符（`%` `_` `[`）与单引号，
  SQL 形如 `SELECT TOP n ... FROM SystemIndex WHERE SCOPE='file:' AND System.ItemNameDisplay LIKE '%q%'`。
- 结果与自建索引按规范化路径生成同一稳定 ID，ViewModel 按 id 去重，只保留分数更高的一条。
- 开关由配置 `enableWindowsSearch` 控制，设置页「搜索」分区可改，保存后热生效；
  关闭本地文件来源时一并停用，避免无谓的索引查询。

## 验收标准

- [ ] 冷启动 3 秒内可搜到常用应用（不等待索引完成）
- [ ] 无网络、无 AI 时普通搜索完全可用
- [ ] 索引暂停/恢复后数据一致，无重复条目
- [ ] 索引状态在管理窗口可见（idle/scanning/paused/error）
