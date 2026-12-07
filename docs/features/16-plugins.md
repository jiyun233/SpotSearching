# F27 插件宿主

**状态**：未开始（仅有接口与版本常量） · 对应清单：[todolist](../planning/todolist.md#f27-插件宿主-)

## 现状

`services/include/spot/services/plugin_host.h` 定义了：

- `kPluginAbiVersion = 1`
- `PluginCapability`（SearchSource / FileType / Command / AiProvider / UiExtension）
- `PluginDescriptor`（id、显示名、版本、ABI 版本、能力位）
- `PluginHost` 接口（Scan / Enable / Disable / Discovered）

`AppPaths::plugin_dir` 已预留目录，但没有加载入口（按边界文档要求，P13 前不开放）。

## 设计要点

| 项 | 约定 |
| --- | --- |
| ABI | 纯 C 结构体 + 函数指针；不传 STL、不传 C++ 对象、不传异常 |
| 版本 | 宿主与插件双向校验 `abi_version`，不一致直接拒绝加载，不做兼容层 |
| 能力 | 插件声明能力位，宿主按需授权；未声明能力一律不可用 |
| 隔离 | 方案未定：进程内受限加载 vs 独立进程（崩溃隔离更好、成本更高） |
| 数据 | 插件不得访问数据库、不得访问其他模块内部结构，只能通过宿主提供的 C 接口 |
| 崩溃 | 插件异常不得带崩宿主；隔离方案未定前不放开发布入口 |

## 计划步骤

1. `plugins/sdk/include/spot/plugin/plugin_api.h`：C 头文件，含入口函数与元数据结构
2. 宿主侧加载器：枚举 `plugin_dir`，校验 ABI 与能力，注册到 `PluginHost`
3. 搜索源插件接入 `DeepSearchSource`（F10 的 L3 通道）
4. 隔离机制定案后补权限模型与沙箱
5. 提供最小示例插件（`plugins/examples/hello-source`）

## 验收标准

- [ ] ABI 版本不匹配的插件被拒绝且给出明确日志
- [ ] 插件崩溃不影响搜索与 UI（依赖隔离方案）
- [ ] 未在 `PluginHost` 声明的能力调用被拒绝
- [ ] 插件目录为空时启动零开销
