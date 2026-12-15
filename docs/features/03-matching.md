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
| 完全匹配 | `EXACT` | 1000 | 折叠后全等（Unicode 简单大小写折叠） | `code` / `éclair` vs `Éclair` |
| 前缀 | `PREFIX` | 800–880 | 从 0 字节起匹配；惩罚 `120×多余码点/总码点`，上限 80 | `vis` → 800 |
| 单词前缀 | `WORD_PREFIX` | 700–750 | 命中点前一码点为分隔符；惩罚按偏移比例，上限 50 | `studio` → 731 |
| 首字母 | `ACRONYM` | 600–640 | 从首词起按顺序匹配各词首码点，允许跳词，跳词扣 4/个（上限 40） | `vsc` → 640 |
| 子串 | `SUBSTRING` | 450–520 | 任意位置出现；按偏移与长度比例扣分，上限 70 | `tudio` → 484 |
| 拼音 | `PINYIN` | 420–440 | ASCII 字母查询命中汉字全拼/首字母；按底层规则给 440/436/432/428/424 | `weixin` / `wx` → `微信` |
| 模糊 | `FUZZY` | 300–400 | 码点按序出现，跨度密度 ≥ 0.5 | `vsl` → 300 |

分带必须严格单调：`EXACT > PREFIX > WORD_PREFIX > ACRONYM > SUBSTRING > PINYIN > FUZZY`。
新增规则时先在本表分配区间，再改 `matcher.c`，并补"区间断言"测试。

## 实现要点

- 大小写折叠使用内置 Unicode 简单折叠表（`utf8_casefold_table.inc`，由 CaseFolding.txt 的 C/S 状态生成，1:1 映射），不依赖系统区域设置；ASCII 走快速路径。
- 折叠后长度可能变化（如 Kelvin 符号 `U+212A` 3 字节折叠为 `k`），前缀/子串命中长度按**候选实际消耗字节数**返回，而不是查询字节数。
- 全部比较在 UTF-8 码点边界上起跳：`is_word_start_at()` 向前回退 `0x80` 掩码的续字节，再解码上一码点。
- 首字母匹配要求第一个词就命中，避免"任意词首"带来的噪声。
- 模糊匹配用游标式双指针遍历；跨度按码点计数而非字节。
- 空查询/空候选直接返回 `NONE`，不返回错误。

## 拼音/首字母规则

- 数据：`core/src/common/pinyin.c` 由 Unihan `kMandarin` + `kHanyuPinlu` 生成，覆盖 CJK 统一表意文字（U+4E00..U+9FFF）与扩展 A（U+3400..U+4DBF），去声调、`ü` 记为 `v`；常见多音字保存主/次两个读音（如 行 `xing/hang`、重 `zhong/chong`、长 `zhang/chang`、地 `de/di`、乐 `le/yue`）。
- 仅当查询全部为 ASCII 且含字母、候选含非 ASCII 字节时尝试；在直接规则（前缀/缩写/子串）之后、模糊之前执行，直接命中优先。
- 每个候选构造两个视图并映射回原始 UTF-8 区间：
  - `joined`：汉字按所选读音直接拼接（`微信` → `weixin`，`地图` → `ditu`）；
  - `spaced`：音节与相邻汉字/ASCII 词之间加空格（`微信` → `wei xin`），供首字母 `ACRONYM` 规则使用。
- 多音字：枚举前 3 个多音字的主/次读音组合（最多 8 组），覆盖 `重庆(chongqing/zhongqing)`、`银行(yinhang)` 等；超过前 3 个的多音字按主读音。
- 返回 `SPOT_MATCH_PINYIN` 与 420–440 质量分带，`start/length` 指向候选原始汉字字节区间。

## 已修正的问题

- 前缀惩罚原先无上限，长候选会把 `PREFIX` 压到 780，跌出 800–880 分带并与 `WORD_PREFIX` 区间重叠。现截断在 80。
- 拼音视图的次读音最初与主读音直接拼接，导致多音字词无法命中；现改为读音组合枚举并映射回原候选区间。

## 测试

`tests/core/test_matcher.cpp`：七条规则各一例、无匹配、空查询、UTF-8 偏移（微信）、分带断言；
新增 Unicode 折叠（拉丁重音/西里尔/希腊/最终 sigma/Kelvin 符号与长度映射）、拼音全拼/首字母/混合英文、多音字与拼音分带断言。
`tests/core/test_file_index.cpp` 与 `test_engine.cpp` 补充文件索引/L1 引擎的拼音与 Unicode 折叠检索用例。

## 已知限制

- 仅做 Unicode 简单 1:1 大小写折叠；`ß → ss` 等多码点全折叠不做展开。
- 拼音数据覆盖 BMP 内的 CJK 统一表意文字与扩展 A，不含扩展 B+ 生僻字；每字最多两个读音（前 3 个多音字参与组合）。
- 无词干、无编辑距离；这些留给插件或 AI 层。
