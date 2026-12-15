# F20/F21/F22/F28 设置、持久化、外观与交付

**状态**：F20、F21、F22 已完成，F28 部分完成 · 对应清单：[todolist](../planning/todolist.md#f20-设置页控件-x)

## F20 设置页控件

九个分区与配置字段（`core/include/spot/config/config.h`）的对应关系：

| 分区 | 绑定字段 | 控件要点 |
| --- | --- | --- |
| General | `hotkey`、当前用户的登录启动注册 | 快捷键校验与冲突处理。登录启动后驻留托盘 |
| Indexing | `index.enableFileIndex`、`index.directories` | 已接入自定义目录增删、索引状态与条目数、暂停/恢复和重建 |
| Search | `search.maxResults`、`search.applications`、`search.files`、`search.sortByName`、`index.enableWindowsSearch` | 应用与本地文件来源独立控制，可叠加 Windows Search 索引。相关性决定纳入结果的条目，按名称时在每个分类内排序 |
| AI | `ai.enabled`、`ai.provider`、`ai.baseUrl`、`ai.model` | Provider 下拉 + 能力位提示；密钥走凭据存储 |
| Web Search | 待加字段 | 默认关闭，开启时明确网络提示 |
| Plugins | 插件目录与启用状态 | ABI/能力展示，加载失败原因可见 |
| Appearance | `theme`、`reduceMotion` | 明/暗/跟随系统，随时减少应用动效 |
| Language | `language` | `system` + 已支持 locale 列表 |
| Advanced | `logging.level`、缓存清理 | 日志目录打开、缓存大小、重建索引 |

设置保存和登录启动通过 `StatusResourceKey` 将所有 `spot_status` 映射到中英文资源。AI Provider、网络聚合和插件启停由对应的后续阶段接入。

## F21 历史记录与持久化

### 查询与启动历史（`core/src/history`）

- 单连接 SQLite，`PRAGMA user_version = 1`，WAL + `busy_timeout`，句柄内单锁串行化全部操作。
- 表：`query_history(query TEXT PRIMARY KEY, last_used, count)`、
  `launch_history(id INTEGER PRIMARY KEY, kind, title, subtitle, target, last_used, count)`。
- 同一查询/同一 id 再次记录时 upsert：`count + 1`、`last_used` 更新，启动历史同时刷新文本字段。
- `recent_queries` / `recent_launches` 按 `last_used` 降序返回，字符串借用句柄内只读 arena，
  下一次调用或销毁后失效。
- 遇到未来版本（`user_version > 1`）不重建、不改数据，直接 `SPOT_ERR_UNSUPPORTED`。
- 外壳在用户打开某条结果时同时写查询历史与启动历史；库不可用时只记警告，不影响搜索。

### L0 缓存持久化（`core/src/cache/query_cache`）

- 单文件 SQLite 快照（`user_version = 1`，默认回滚日志），整体写入在单个事务内完成。
- 启动时 `spot_query_cache_load`：文件缺失返回 `NOT_FOUND`，损坏或版本不符返回 `PARSE`，
  两种情况都保持当前缓存不变；成功时先构建临时缓存再整体替换，超出上限的部分按 LRU 截断，
  时间戳钳制到 `[0, now]`。
- 退出时 `spot_query_cache_save` 覆盖写入；外壳只在文件存在时加载，首次运行不打警告。

### 配置

- `ConfigurationManager` 将 JSON 写入同目录的独立临时文件，刷盘后通过 `MoveFileEx` 替换正式文件。
  目标被占用导致替换失败时，保留旧配置并清理本次临时文件，该路径有回归测试。
- `Reload()` 重新读盘并整体替换；失败时保留当前配置（损坏文件有回归测试）。
- 热生效：保存或重载成功后立即应用结果上限、来源开关、排序偏好、日志等级与 Windows Search 开关，
  并刷新当前查询；主题、语言仍通过各自的回调通知窗口。

## F22 外观

- 两个窗口跟随系统主题或应用的浅色、深色选择。高对比度启用时，使用系统色作为实色背景，搜索结果用清晰的选中轮廓。
- 搜索面板使用 Thin 亚克力，设置窗口使用 Mica。材质不可用时使用主题底色。
- 应用的减少动画选项和 Windows 的动画设置都可以关闭窗口、页面和图标高亮过渡。相关控件有屏幕阅读器标签。

## F28 打包、更新与 CI

| 项 | 实现 |
| --- | --- |
| 安装包 | `installer/SpotSearching.iss`（Inno Setup 6）+ `scripts/package.ps1`；按用户安装到 `%LOCALAPPDATA%\Programs\SpotSearching`，无需管理员权限；`MinVersion=10.0.17763`；升级覆盖安装，用户数据保留 |
| 运行时依赖 | 收集 WinAppSDK 自包含 DLL、`resources.pri`、`xaml\`、`spot_plugin_worker.exe`、vcpkg DLL；从 `VC\Redist\MSVC\<版本>\x64\Microsoft.VC*.CRT` 复制 VC++ 运行库，干净系统无需预装 Redistributable |
| 更新清单 | `latest.json` / `latest-<channel>.json`：`version`、`channel`、`installerUrl`、`sha256`、`notesUrl`、`signatureRequired`；`BaseUrl` 为空时使用安装包文件名 |
| 检查更新 | `services/update_service` 用 WinHTTP 读取 HTTPS 清单，按数字版本比较；启动时自动检查（`updates.enabled` 且 `manifestUrl` 非空），发现新版本发托盘通知，设置页「高级」显示安装按钮 |
| 下载校验 | HTTP 响应直接落盘（`HttpRequest::download_path`），有 512 MB 上限；SHA-256 必须匹配；清单 `signatureRequired=true` 时再走 Authenticode（`platform::VerifyAuthenticode`） |
| 签名 | 发布流程用 `signtool` 给安装包签名并在清单标记 `signatureRequired=true`；仓库不包含证书，CI 默认生成 `signatureRequired=false` 的清单 |
| 回滚 | 安装器把自己复制到 `%LOCALAPPDATA%\SpotSearching\update\cache\SpotSearching-Setup-<版本>.exe`；设置页列出低于当前版本的缓存安装包，可静默重装回滚，安装完成后以 `--startup` 托盘模式重启 |
| 崩溃转储 | `platform::InstallCrashHandler` 在 `wWinMain` 最早期安装；未处理异常与 `std::terminate` 写 minidump + 文本摘要到 `%LOCALAPPDATA%\SpotSearching\crashes` |
| 诊断收集 | 设置页「高级 → 导出诊断包」收集轮转日志、崩溃转储、`settings.json` 与系统信息；优先用系统 `tar.exe` 打成 zip，失败时保留文件夹 |
| CI | `format`（clang-format 18.1.8）、`windows`（Debug + `/WX` + CTest）、`ui`（Release 外壳构建 + Inno Setup 打包 + 上传 zip/安装包/`latest.json`/`SHA256SUMS.txt`） |

验收状态：

- [x] 安装包在本机 Windows 11 上静默安装、启动、卸载通过（干净 Windows 10 1809 未实机验证，已按 app-local 方式带齐 VC++ 运行库与 WinAppSDK 自包含文件）
- [x] 更新清单解析、版本比较、通道过滤、哈希不匹配、签名要求、缓存复用与回滚列表有单元测试
- [x] CI 在 PR 上跑格式、Debug 构建与全部 CTest；Windows 外壳 Release 构建与产物归档见 `ui` job
- [x] 崩溃转储与诊断包已实现并有单元测试（诊断包）

发布清单示例（`scripts/package.ps1 -BaseUrl https://example.com/spotsearching/releases` 自动生成）：

```json
{
  "version": "0.2.0",
  "channel": "stable",
  "installerUrl": "https://example.com/spotsearching/releases/SpotSearching-Setup-0.2.0.exe",
  "sha256": "<64 位小写十六进制>",
  "notesUrl": "https://example.com/spotsearching/releases/RELEASE-0.2.0.md",
  "signatureRequired": false
}
```

发布步骤：改 `core/include/spot/common/version.h` 与 `CMakeLists.txt` / `vcpkg.json` 的版本 →
`scripts/package.ps1 -Config Release -BaseUrl <发布目录 URL>` → 签名安装包（可选）→
上传安装包、`latest.json`、`SHA256SUMS.txt` → 在设置页「高级」填写清单 URL 并检查。
