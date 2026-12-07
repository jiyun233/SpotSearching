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
| 部分完成 | 3 |
| 未开始 | 13 |
| 加权完成度 | **48%**（部分完成按 0.5 计） |

计算方式：`(12 + 3 × 0.5) / 28 = 48.2%` → 取整 **48%**。
若只统计已开工范围（P0–P2，F01–F15），完成度为 `13.5 / 15 = 90%`。

## 2. 按阶段

| 阶段 | 功能 | 完成 | 部分 | 未开始 | 状态 |
| --- | --- | --- | --- | --- | --- |
| P0 工程与基础设施 | F01–F02 | 2 | 0 | 0 | ✅ |
| P1 搜索核心 | F03–F10 | 8 | 0 | 0 | ✅ |
| P1 平台与界面 | F11–F14 | 2 | 2 | 0 | 🟡 |
| P2 窗口行为 | F15 | 0 | 1 | 0 | 🟡 |
| P3 应用发现 | F16 | 0 | 0 | 1 | ⬜ |
| P5 索引 | F17–F19 | 0 | 0 | 3 | ⬜ |
| P6 设置界面 | F20 | 0 | 0 | 1 | ⬜ |
| P7 数据与运行时 | F21 | 0 | 0 | 1 | ⬜ |
| P8 外观 | F22 | 0 | 0 | 1 | ⬜ |
| P9–P11 AI | F23–F25 | 0 | 0 | 3 | ⬜ |
| P12 网络搜索 | F26 | 0 | 0 | 1 | ⬜ |
| P13 插件 | F27 | 0 | 0 | 1 | ⬜ |
| P14 交付 | F28 | 0 | 0 | 1 | ⬜ |

## 3. 按模块

| 模块 | 状态 | 说明 |
| --- | --- | --- |
| `core/`（C17） | ✅ 完成 | 匹配、评分、排序、引擎、缓存、线程池、配置全部实现并有测试 |
| `platform/windows` | ✅ 完成 | 路径、UTF、日志、Shell；快捷键与图标待 P2/P3 |
| `services/` | ✅ 完成（L0/L1） | Coordinator 与 ConfigurationManager 可用；索引/AI/插件仅接口 |
| `ui/` | ✅ 完成 | Strings、LauncherViewModel 有测试；无 XAML 依赖 |
| `apps/launcher` | 🟡 骨架 | 两个窗口可用；数据源与快捷键未接 |
| `tests/` | ✅ 完成 | 65 个用例，MSVC 下全部通过 |
| `scripts/` | ✅ 完成 | build.ps1 / test.ps1 |
| `docs/` | ✅ 完成 | 架构边界 + 规划 + 功能细节 |

## 4. 验证状态（关键）

| 验证项 | 结果 | 证据 |
| --- | --- | --- |
| MSVC 编译核心与测试 | ✅ | MSVC 19.52.37029 / Ninja / Debug，零警告 |
| CTest 全部用例 | ✅ 65/65 | `ctest --test-dir out/build/debug` |
| MinGW 交叉编译（C 核心） | ✅ | 早期用 gcc 16.2 验证，243 项断言 |
| vcpkg manifest 安装 | ✅ | yyjson / spdlog / sqlite3 / gtest |
| Release 配置构建 | ⬜ 未执行 | 待跑 `-Config Release` |
| WinUI 3 外壳 MSBuild | ⛔ 需完整 VS IDE | 已装 UniversalBuildTools，MSB8020 消失；但 Build Tools 下 NuGet 固定还原 native 资产，与 UAP 工程要求冲突 |
| 实际运行 Launcher | ⛔ 依赖上一条 | 在完整 Visual Studio 中构建后验证 |

## 5. 下次开工建议顺序

1. **F13/F15 收尾**：外壳构建通过后，补全局快捷键与单实例激活，Launcher 才具备日常可用性。
2. **F16 应用发现**：让 L1 索引有数据，是"能搜到东西"的最小闭环。
3. **F20 + F08 联动**：设置页控制 `maxResults` 等字段，验证配置热生效。
4. **F17/F18**：SQLite 与文件索引，工作量大，建议独立分支推进。

## 6. 风险与阻塞

| 风险 | 影响 | 缓解 |
| --- | --- | --- |
| 缺少「Windows 应用程序开发」工作负载 | WinUI 外壳无法构建（MSB8020） | 在 VS Installer 安装该工作负载；在此之前用 `build.ps1` 默认跳过 UI |
| WinAppSDK 版本与 VS 18 工具集兼容性 | UI 无法构建 | `.vcxproj` 已适配：工具集 v145、`CppWinRTPackage=true`、显式 OutDir、SDK 兜底 |
| vcpkg 动态库分发 | 打包体积与 DLL 缺失 | F28 统一处理，或改 `x64-windows-static-md` |
| Windows Search 与自建索引去重 | 结果重复 | 统一路径规范化规则（F17 设计前提） |
| llama.cpp sidecar 协议未定 | AI 阶段返工 | P10 前写入 `boundaries.md` |
