# 进度总览

> 本文件是**唯一**的进度统计来源；`todolist.md` 负责明细，本文件负责汇总。
> 更新规则：勾选/取消 `todolist.md` 条目后，同步修改这里的数字与表格。

最后更新：2026-12-07

---

## 1. 总体数字

| 指标 | 数值 |
| --- | --- |
| 功能条目总数 | 28（F01–F28） |
| 已完成 | 12 |
| 部分完成 | 6（F13、F14、F15、F16、F17、F22） |
| 未开始 | 10 |
| 加权完成度 | **54%**（部分完成按 0.5 计） |

计算方式：`(12 + 6 × 0.5) / 28 = 53.6%` → 取整 **54%**。
若只统计已开工范围（P0–P8，F01–F22），完成度为 `15 / 22 = 68%`。

## 2. 按阶段

| 阶段 | 功能 | 完成 | 部分 | 未开始 | 状态 |
| --- | --- | --- | --- | --- | --- |
| P0 工程与基础设施 | F01–F02 | 2 | 0 | 0 | ✅ |
| P1 搜索核心 | F03–F10 | 8 | 0 | 0 | ✅ |
| P1 平台与界面 | F11–F14 | 2 | 2 | 0 | 🟡 |
| P2 窗口行为 | F15 | 0 | 1 | 0 | 🟡 |
| P3 应用发现 | F16 | 0 | 1 | 0 | 🟡 |
| P5 索引 | F17–F19 | 0 | 1 | 2 | 🟡 |
| P6 设置界面 | F20 | 0 | 0 | 1 | ⬜ |
| P7 数据与运行时 | F21 | 0 | 0 | 1 | ⬜ |
| P8 外观 | F22 | 0 | 1 | 0 | 🟡 |
| P9–P11 AI | F23–F25 | 0 | 0 | 3 | ⬜ |
| P12 网络搜索 | F26 | 0 | 0 | 1 | ⬜ |
| P13 插件 | F27 | 0 | 0 | 1 | ⬜ |
| P14 交付 | F28 | 0 | 0 | 1 | ⬜ |

## 3. 按模块

| 模块 | 状态 | 说明 |
| --- | --- | --- |
| `core/`（C17） | ✅ 完成 | 匹配、评分、排序、引擎、缓存、线程池、配置、SQLite FTS5 索引（L2）全部实现并有测试 |
| `platform/windows` | ✅ 完成 | 路径、UTF、日志、Shell、快捷键、托盘 |
| `services/` | 🟡 进行中 | Coordinator（L0→L1→L2）、ConfigurationManager、应用发现可用；AI/插件仅接口 |
| `ui/` | ✅ 完成 | Strings、LauncherViewModel 有测试；无 XAML 依赖 |
| `apps/launcher` | 🟡 可用 | 两个窗口、Spotlight 面板（亚克力/圆角/动效）、图标、快捷键与托盘已接；Fluent 主题切换已通 |
| `tests/` | ✅ 完成 | 82 个用例，MSVC 下全部通过 |
| `scripts/` | ✅ 完成 | build.ps1 / test.ps1 |
| `docs/` | ✅ 完成 | 架构边界 + 规划 + 功能细节 |

## 4. 验证状态（关键）

| 验证项 | 结果 | 证据 |
| --- | --- | --- |
| MSVC 编译核心与测试 | ✅ | MSVC 19.52.37029 / Ninja / Debug，零警告 |
| CTest 全部用例 | ✅ 82/82 | `ctest --test-dir out/build/debug` |
| MinGW 交叉编译（C 核心） | ✅ | 早期用 gcc 16.2 验证，243 项断言 |
| vcpkg manifest 安装 | ✅ | yyjson / spdlog / sqlite3（含 fts5 特性）/ gtest |
| Release 配置构建 | ⬜ 未执行 | 待跑 `-Config Release` |
| WinUI 3 外壳 MSBuild | ✅ | 运行时 XAML；Build Tools（MSVC 14.52）直接构建出 `SpotSearching.exe` |
| 实际运行 Launcher | ✅ | 启动后窗口正常，中英文文案、主题样式、设置窗口导航均验证通过 |
| 应用发现（P3） | ✅ | 开始菜单 + App Paths 共 205 项，后台索引 70 ms；搜索 `chrome` 命中 Google Chrome 与 chrome |
| 结果图标（F16） | ✅ | 搜索结果每行显示 32×32 Shell 图标（截图确认 Chrome 图标正常） |
| L2 索引（F17） | ✅ | 库 `%LOCALAPPDATA%\SpotSearching\data\spotsearching.db`：schema_version=1、journal_mode=wal、205 条；FTS5 前缀查询 `"chrome"*` 命中 |
| Fluent 外观（F22） | ✅ | 截图确认：Launcher 亚克力 + 圆角 + 入场动效；设置窗口 Mica + 自定义标题栏 + 卡片；下拉框切「深色」后两窗口即时换肤且 `settings.json` 写入 `"theme": "dark"`（已复位为 system） |
| Spotlight 化（F13/F22） | ✅ | Thin 亚克力 + 无描边圆角窗口（清理 Win32 边框与 DWM 描边，截图确认白边消失）；160 ms 入场 / 90 ms 收起；搜索 `chrome`、重复唤起保留查询、Esc 收起后清空并再次唤起均已验证 |

## 5. 下次开工建议顺序

1. **F18 文件索引**：默认目录扫描 + `ReadDirectoryChangesW` 增量，把 L2 的内容源从应用换成文件。
2. **F16 收尾**：UWP 应用枚举（`shell:AppsFolder`）与索引增量刷新。
3. **F20 + F08 联动**：设置页控制 `maxResults`、索引目录，验证配置热生效。
4. **F19 Windows Search**：作为 L3 深搜接入，失败静默降级。

## 6. 风险与阻塞

| 风险 | 影响 | 缓解 |
| --- | --- | --- |
| 运行时 XAML 无编译期校验 | 布局写错在启动时才暴露 | 启动失败会写 `%TEMP%\SpotSearching.startup.log`，按 `x:Name` 逐项核对 |
| 无预编译头导致外壳编译较慢 | 单编译单元约 20–30 秒 | 只改窗口代码时增量编译；全量重建约 3 分钟 |
| WinAppSDK 版本与 VS 18 工具集兼容性 | UI 无法构建 | `.vcxproj` 已适配：工具集 v145、`CppWinRTPackage=true`、显式 OutDir、SDK 兜底 |
| vcpkg 动态库分发 | 打包体积与 DLL 缺失 | 构建期 `CopyRuntimeDlls` 已覆盖 Debug；F28 统一处理发布包 |
| Windows Search 与自建索引去重 | 结果重复 | 统一路径规范化规则（F17 设计前提） |
| llama.cpp sidecar 协议未定 | AI 阶段返工 | P10 前写入 `boundaries.md` |
