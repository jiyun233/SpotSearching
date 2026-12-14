# F20/F21/F22/F28 设置、持久化、外观与交付

**状态**：F20、F22 已完成，F21、F28 部分完成 · 对应清单：[todolist](../planning/todolist.md#f20-设置页控件-x)

## F20 设置页控件

九个分区与配置字段（`core/include/spot/config/config.h`）的对应关系：

| 分区 | 绑定字段 | 控件要点 |
| --- | --- | --- |
| General | `hotkey`、当前用户的登录启动注册 | 快捷键校验与冲突处理。登录启动后驻留托盘 |
| Indexing | `index.enableFileIndex`、`index.directories` | 已接入自定义目录增删、索引状态与条目数、暂停/恢复和重建 |
| Search | `search.maxResults`、`search.applications`、`search.files`、`search.sortByName` | 应用与本地文件来源独立控制。相关性决定纳入结果的条目，按名称时在每个分类内排序 |
| AI | `ai.enabled`、`ai.provider`、`ai.baseUrl`、`ai.model` | Provider 下拉 + 能力位提示；密钥走凭据存储 |
| Web Search | 待加字段 | 默认关闭，开启时明确网络提示 |
| Plugins | 插件目录与启用状态 | ABI/能力展示，加载失败原因可见 |
| Appearance | `theme`、`reduceMotion` | 明/暗/跟随系统，随时减少应用动效 |
| Language | `language` | `system` + 已支持 locale 列表 |
| Advanced | `logging.level`、缓存清理 | 日志目录打开、缓存大小、重建索引 |

设置保存和登录启动通过 `StatusResourceKey` 将所有 `spot_status` 映射到中英文资源。AI Provider、网络聚合和插件启停由对应的后续阶段接入。

## F21 历史记录与持久化

- 表：`query_history(query, last_used, count)`、`launch_history(item_id, last_used, count)`。
- L0 缓存当前是易失的：启动后第一次输入没有"最近"来源。持久化方案有两种，
  二选一需实测：写入 SQLite（与 F17 同库）或单独的 JSON 快照。
- `ConfigurationManager` 将 JSON 写入同目录的独立临时文件，刷盘后通过 `MoveFileEx` 替换正式文件。目标被占用导致替换失败时，保留旧配置并清理本次临时文件，该路径已有回归测试。
- 热生效：结果上限和自定义目录在后台保存成功后立即更新，快捷键和主题已可在设置页调整。其他字段的运行时应用待实现。

## F22 外观

- 两个窗口跟随系统主题或应用的浅色、深色选择。高对比度启用时，使用系统色作为实色背景，搜索结果用清晰的选中轮廓。
- 搜索面板使用 Thin 亚克力，设置窗口使用 Mica。材质不可用时使用主题底色。
- 应用的减少动画选项和 Windows 的动画设置都可以关闭窗口、页面和图标高亮过渡。相关控件有屏幕阅读器标签。

## F28 打包、更新与 CI

| 项 | 现状 | 待定内容 |
| --- | --- | --- |
| 安装包 | 未定 | unpackaged 应用需要自建安装器（MSIX 与"无标识"要求冲突） |
| 运行时依赖 | WinAppSDK 自包含已开启 | 需确认自包含模式下 `resources.pri` 与 DLL 布局 |
| vcpkg DLL | `spdlog`/`sqlite3`/`yyjson` 为动态库 | 打包时必须随 exe 分发（或改用 static-md triplet） |
| 自动更新 | 未定 | 渠道、签名、回滚策略 |
| CI | 已配置 clang-format、Windows 原生层 Debug 构建和 CTest | WinUI 外壳构建、可运行产物归档 |
| 诊断 | 只有日志 | 崩溃转储（`MiniDumpWriteDump`）与日志打包 |

## 验收标准

- [ ] 设置修改后无需重启即生效（除语言/主题需刷新窗口）
- [ ] 配置写坏（断电模拟）后仍能启动并回落默认值
- [ ] 安装包在干净 Windows 10 1809 机器上可运行
- [ ] CI 在 PR 上跑通构建与全部测试
