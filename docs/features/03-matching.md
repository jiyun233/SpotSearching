# F03 匹配算法

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f03-匹配算法-x)

## 入口

```c
spot_status spot_matcher_match(spot_str query, spot_str candidate, spot_match *out);
```

`out->kind == SPOT_MATCH_NONE` 表示未命中；否则 `quality` 落在该规则的分带内。
`start` / `length` 是候选串中的 UTF-8 字节偏移与长度，供 UI 高亮使用。

## 规则与分带（自上而下短路）

| 规则 | kind | quality | 触发条件 | 例子（候选 `Visual Studio Code`） |
| --- | --- | --- | --- | --- |
| 完全匹配 | `EXACT` | 1000 | ASCII 大小写不敏感全等 | `code` |
| 前缀 | `PREFIX` | 800–880 | 从 0 字节起匹配；惩罚 `120×多余码点/总码点`，上限 80 | `vis` → 800 |
| 单词前缀 | `WORD_PREFIX` | 700–750 | 命中点前一码点为分隔符；惩罚按偏移比例，上限 50 | `studio` → 731 |
| 首字母 | `ACRONYM` | 600–640 | 从首词起按顺序匹配各词首码点，允许跳词，跳词扣 4/个（上限 40） | `vsc` → 640 |
| 子串 | `SUBSTRING` | 450–520 | 任意位置出现；按偏移与长度比例扣分，上限 70 | `tudio` → 484 |
| 模糊 | `FUZZY` | 300–400 | 码点按序出现，跨度密度 ≥ 0.5 | `vsl` → 300 |

分带必须严格单调：`EXACT > PREFIX > WORD_PREFIX > ACRONYM > SUBSTRING > FUZZY`。
新增规则时先在本表分配区间，再改 `matcher.c`，并补"区间断言"测试。

## 实现要点

- 全部比较在字节层完成，但只在 **UTF-8 码点边界**上起跳：
  `is_word_start_at()` 向前回退 `0x80` 掩码的续字节，再解码上一码点。
- 首字母匹配要求第一个词就命中，避免"任意词首"带来的噪声。
- 模糊匹配用游标式双指针遍历，不分配内存；跨度按码点计数而非字节。
- 空查询/空候选直接返回 `NONE`，不返回错误。

## 已修正的问题

- 前缀惩罚原先无上限，长候选会把 `PREFIX` 压到 780，跌出 800–880 分带并与 `WORD_PREFIX` 区间重叠。现截断在 80。

## 测试

`tests/core/test_matcher.cpp`：六条规则各一例、无匹配、空查询、UTF-8 偏移（微信）、分带断言。

## 已知限制

- 大小写折叠仅限 ASCII。非 ASCII 的大小写/重音归一应在**索引写入前**由平台层完成（F16/F17），核心不做区域设置相关处理。
- 无拼音、无词干、无编辑距离；这些留给插件或 AI 层。
