# F20/F21/F22/F28 设置、持久化、外观与交付

**状态**：部分完成 · 对应清单：[todolist](../planning/todolist.md#f20-设置页控件-)

## F20 设置页控件

九个分区与配置字段（`core/include/spot/config/config.h`）的对应关系：

| 分区 | 绑定字段 | 控件要点 |
| --- | --- | --- |
| General | `hotkey`、开机启动（待加字段） | 快捷键捕获控件需识别冲突与保留键 |
| Indexing | `index.enableFileIndex`、`index.directories` | 已接入自定义目录增删、索引状态与条目数、暂停/恢复和重建 |
| Search | `search.maxResults`、`index.enableWindowsSearch` | 结果上限已接入并即时生效，来源开关待实现 |
| AI | `ai.enabled`、`ai.provider`、`ai.baseUrl`、`ai.model` | Provider 下拉 + 能力位提示；密钥走凭据存储 |
| Web Search | 待加字段 | 默认关闭，开启时明确网络提示 |
| Plugins | 插件目录与启用状态 | ABI/能力展示，加载失败原因可见 |
| Appearance | `theme` | 明/暗/跟随系统 |
| Language | `language` | `system` + 已支持 locale 列表 |
| Advanced | `logging.level`、缓存清理 | 日志目录打开、缓存大小、重建索引 |

还需要建立 **错误码 → resw key** 映射表（`spot_status` 全覆盖），否则失败路径只能显示原始名字。

## F21 历史记录与持久化

- 表：`query_history(query, last_used, count)`、`launch_history(item_id, last_used, count)`。
- L0 缓存当前是易失的：启动后第一次输入没有"最近"来源。持久化方案有两种，
  二选一需实测：写入 SQLite（与 F17 同库）或单独的 JSON 快照。
- `ConfigurationManager` 将 JSON 写入同目录的独立临时文件，刷盘后通过 `MoveFileEx` 替换正式文件。目标被占用导致替换失败时，保留旧配置并清理本次临时文件，该路径已有回归测试。
- 热生效：结果上限和自定义目录在后台保存成功后立即更新，快捷键和主题已可在设置页调整。其他字段的运行时应用待实现。

## F22 外观

- 主题：`Application::RequestedTheme` + 跟随系统（`UISettings`）。
- 透明/亚克力：unpackaged WinUI 3 上 `DesktopAcrylicBackdrop` 可用性需先做最小验证，
  不可用时退回纯色背景，不要卡在效果上。
- 动画：结果出现使用轻量过渡（`ConnectedAnimation` 或 `EntranceThemeTransition`），
  必须尊重"减少动画"无障碍设置。
- 高对比度与屏幕阅读器 Name 属性需随控件一起实现。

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
