[![Platform](https://img.shields.io/badge/Platform-Windows%2010%201809%2B-0078D4)](#)
[![C17](https://img.shields.io/badge/C-17-283593)](#)
[![C%2B%2B20](https://img.shields.io/badge/C%2B%2B-20-00599C)](#)
[![WinUI 3](https://img.shields.io/badge/UI-WinUI%203-0067C0)](#)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue)](LICENSE)
[![Tests](https://img.shields.io/badge/tests-65%20passed-brightgreen)](docs/planning/progress.md)

Windows 桌面搜索启动器（类 macOS Spotlight），渐进式搜索 + 应用/文件搜索 + 可选 AI 与插件。

项目基于 **C17 + C++20 + WinUI 3 + CMake** 开发

> 项目目前仍在积极开发中：原生搜索核心已实现并通过测试，WinUI 外壳与管理窗口为可运行骨架，
> 文件索引、AI 与插件尚未开始。进度见 [progress.md](docs/planning/progress.md)。

## 主要功能

### 渐进式搜索

* L0 查询缓存：记住用户对某个查询的选择，下一次输入即时命中
* L1 内存引擎：应用/命令等小规模候选项，一次按键内完成匹配与排序
* L2 / L3 预留：SQLite + FTS5 与 Windows Search、插件搜索源
* Query ID 隔离：旧查询的迟到结果一律丢弃，不污染新结果
* 结果按来源批次增量到达，UI 只负责合并与展示

### 匹配与排序

* 六种匹配规则：完全、前缀、单词前缀、首字母、子串、模糊子序列
* UTF-8 码点安全，不会把查询切进多字节字符中间
* 评分 = 匹配质量 + 新鲜度 + 使用频次 + 来源权重，固定项无条件置顶
* 稳定排序与按 id 去重，跨批次顺序可复现

### Launcher 窗口

* 轻量搜索框 + 结果列表，键盘 Enter / ↑ / ↓ / Esc 操作
* 打开目标后回写 L0 缓存，形成"越用越准"的闭环
* 后台结果经 `DispatcherQueue` 切回 UI 线程，不阻塞输入

### 管理窗口

* 与 Launcher 同进程、独立窗口，关闭不影响 Launcher
* 常规 / 索引 / 搜索 / AI / 网络搜索 / 插件 / 外观 / 语言 / 高级 九个分区骨架
* 分区标题与描述来自 `.resw`，中英文同步维护

### 国际化

* `zh-CN` / `en-US` 资源文件，缺失回退 `en-US`
* 核心层只返回错误码与固定标记，界面文案统一由资源层提供
* 占位符 `{0}` 格式化，禁止在调用点拼接句子

### 可选 AI 与插件

* AI、网络搜索、插件全部为可选扩展，普通搜索不依赖它们
* 本地模型以独立子进程（llama.cpp sidecar）运行，默认关闭
* 插件使用独立 C ABI，ABI 版本不匹配直接拒绝加载

### 工程质量

* CMake + vcpkg manifest（固定 baseline）+ Ninja / MSBuild 混合构建
* 65 个 GoogleTest 用例，CTest 统一调度
* clang-format / clang-tidy + `.editorconfig`，格式由 CI 强制
* GitHub Actions：格式检查 + MSVC 构建与测试

## 快速开始

前置条件：

1. Visual Studio 2022/2026 Build Tools，「使用 C++ 的桌面开发」工作负载（无需完整 VS IDE）
2. CMake ≥ 3.28、git
3. 构建 UI 不需要额外的「Windows 应用程序开发」工作负载：外壳使用运行时 XAML

```powershell
./scripts/build.ps1 -Config Debug      # 构建原生库 + WinUI 外壳
./scripts/test.ps1                     # 构建 Debug 并运行 ctest
./scripts/check.ps1                    # 编译警告检查 + 代码格式检查（-Tidy 追加 clang-tidy）
./scripts/run.ps1                      # 构建并启动应用
```

CLion 用户可直接使用仓库内的 `Run SpotSearching` / `Build Native (Debug)` / `Test All` 运行配置。

## 文档

| 文档 | 内容 |
| --- | --- |
| [AGENTS.md](AGENTS.md) | 技术决策、代码规范、改动指引（Agent 与人类协作者必读） |
| [docs/architecture/boundaries.md](docs/architecture/boundaries.md) | 技术实现边界：分层依赖、ABI、线程、存储、AI、插件 |
| [docs/planning/todolist.md](docs/planning/todolist.md) | 全部功能条目与完成状态 |
| [docs/planning/progress.md](docs/planning/progress.md) | 进度统计、验证状态与风险 |
| [docs/features/](docs/features/) | 每个功能的实现细节 |

## 参与贡献

欢迎各种形式的贡献！欢迎提交 issues 和 pull requests。

在使用 Agent 开发本项目之前，请先让您的 Agent 遵循 [AGENTS.md](AGENTS.md)。

## 技术栈

| 技术 | 用途 |
| --- | --- |
| C17 | 核心搜索、评分、缓存、配置 |
| C++20 | 平台层、应用服务、UI 逻辑 |
| WinUI 3 + C++/WinRT | 桌面界面与窗口 |
| XAML | 界面描述 |
| CMake + Ninja | 原生库构建 |
| MSBuild | WinUI 外壳构建 |
| vcpkg | 第三方依赖管理 |
| SQLite + FTS5 | L2 全文索引（规划中） |
| GoogleTest + CTest | 单元测试与调度 |
| clang-format / clang-tidy | 格式与静态检查 |

## 开源许可

本项目基于 [Apache License 2.0](LICENSE) 开源，请遵循开源许可进行二次开发。
