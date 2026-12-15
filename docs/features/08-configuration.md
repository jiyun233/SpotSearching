# F08 配置持久化

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f08-配置持久化-x)

## 文件位置

`%LOCALAPPDATA%\SpotSearching\config\settings.json`（由 `platform::AppPaths` 决定，代码中不拼路径）。

## Schema

```json
{
  "schema": 1,
  "language": "system",
  "theme": "system",
  "hotkey": "Alt+Space",
  "search": { "maxResults": 20 },
  "index": { "enableWindowsSearch": true, "enableFileIndex": true, "directories": ["D:\\Work"] },
  "logging": { "level": 2 },
  "ai": {
    "enabled": false,
    "provider": "",
    "baseUrl": "",
    "model": "",
    "activeProvider": "",
    "builtinSeeded": true,
    "providers": [],
    "semanticSearch": { "enabled": false, "uploadConsent": false, "candidates": 200, "includeApps": true },
    "contentIndex": {
      "enabled": false,
      "model": "text-embedding-3-small",
      "directories": ["D:\\Docs"]
    },
    "webSearch": { "enabled": false, "summary": true }
  },
  "plugins": { "enabled": ["hello-source"] }
}
```

| 字段 | 类型 | 约束 |
| --- | --- | --- |
| `language` | 固定长度字符串 | `"system"` / BCP-47 locale |
| `theme` | 固定长度字符串 | `"system"` / `"light"` / `"dark"` |
| `hotkey` | 固定长度字符串 | 形如 `Alt+Space`，解析在 F15 |
| `search.maxResults` | int | 钳制 1..200 |
| `index.directories` | string[] | 去重（ASCII 大小写不敏感），core 不校验存在性 |
| `logging.level` | int | 钳制 0..5，对应 `spot_log_level` |
| `ai.*` | 标量/对象 | **不存密钥**，密钥走 DPAPI/Credential Manager（F23）；`ai.providers` 首次启动由 `ConfigurationManager` 写入内置预设，`ai.builtinSeeded` 防止删除后再次补齐 |
| `ai.contentIndex` | 对象 | F25 内容向量索引：`enabled` 默认 `false`；`model` 为向量模型；`directories` 为显式授权的目录列表（同时作为内容读取/上传范围），重复项忽略 |
| `ai.webSearch` | 对象 | F26 网络搜索：`enabled` 默认 `false`（关闭时零出站请求）；`summary` 默认 `true`（有可用 Chat Provider 时为结果生成 AI 摘要） |
| `plugins.enabled` | string[] | F27 已启用插件 id 列表（ASCII 大小写不敏感去重）；默认空，所有插件默认不启用 |

## 载入规则

- 文件不存在 → `SPOT_ERR_NOT_FOUND`，对象保持默认值（`ConfigurationManager` 会写回默认文件）。
- JSON 非法或根不是对象 → `SPOT_ERR_PARSE`，保留默认值，不覆盖磁盘文件。
- 未知字段忽略；缺字段用默认值；越界值钳制。目的是"坏配置不阻断启动"。

## 写回规则

- 覆盖写当前文件（**非原子**，F21 改为临时文件 + rename）。
- 写前确保父目录存在（`ConfigurationManager::Save`）。
- 保存失败返回 `SPOT_ERR_IO` 并记日志，不抛异常。

## 字符串与路径

- core 接收 UTF-8 路径，Windows 下用 `_wfopen` 打开，避免非 ASCII 用户名乱码。
- 所有定长字段用 `copy_text` 截断并保证 `'\0'` 结尾。

## 测试

`tests/core/test_config.cpp`：默认值、round-trip、缺失文件、非法 JSON、非对象根、
越界钳制、目录去重/删除、非法参数、内容索引配置 round-trip 与旧配置默认关闭、插件启用列表 round-trip。
`tests/services/test_configuration_manager.cpp`：首次 Load 自动落盘、保存后重载、损坏文件保留默认值。
