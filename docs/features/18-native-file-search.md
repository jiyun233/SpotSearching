# 原生本地文件模糊搜索

## 决策（2026-12-07）

独立实现 Windows 公开的 NTFS MFT + USN 机制，不依赖 Everything 客户端或 SDK。
普通权限保留完整的目录采集路径。索引只覆盖配置目录，默认 Desktop / Documents /
Downloads / Pictures / Videos，不索引文件内容、不在启动或键盘输入的同步路径扫描磁盘。

## 模块与实施顺序

1. M1 / core：自有名称池、父目录序号、Unicode 码点倒排候选、前缀范围检索、Top-K；
   支持 exact/prefix/word-prefix/acronym/substring/有序子序列及空格分词 AND；新增 C ABI 与 RAII。
2. M2 / platform：路径规范化与 invariant 小写；NTFS MFT 枚举与 USN 变更；
   无权限、非 NTFS、网络目录使用目录枚举与递归变化通知；不跟随目录重解析点。
3. M3 / services：独立索引线程、范围去重、取消/暂停、后台重建与不可变快照发布；
   恢复与原子持久化；错误保留上一个完整快照，不发布半成品。
4. M4 / launcher：文件数据源接入渐进搜索；L1 应用先返回，文件结果随后合并；
   只保留最新查询、统一路径 ID、结果总数上限，退出先停止索引与查询再销毁存储。
5. M5 / 验证：临时目录集成测试、Unicode/多词/模糊/排序/取消/去重/快照隔离；
   合成大数据 Release 基准，记录规模、内存、建库耗时及 p50/p95，不承诺未经验证的毫秒数。
6. M6 / 权限与发布：独立特权索引服务、受限 IPC、服务安装/卸载、逐用户访问范围验证。
   此模块独立交付；未安装时普通权限实际使用目录路径，不要求用户以管理员运行 UI。

## 检索契约

- 搜索仅访问已发布的内存快照，不打开文件、不读取 Shell 属性、不访问 SQLite。
- 字符倒排只是无漏召回的必要条件过滤；最终调用核心匹配器检查字符顺序与质量。
- 短词优先访问前缀范围；只有能证明现有 Top-K 的质量高于剩余候选上界时才提前结束。
- 多词逐词匹配名称并取平均质量；不是编辑距离纠错或拼音搜索。
- 查询词先匹配文件名；未命中时回退到祖先目录分量（不含根行），路径命中质量按 3/4 缩放，
  保证直接文件名命中始终排在路径命中之前。
- 目录父子结构避免为每条文件重复存储完整路径；仅为 Top-K 展开路径。
  构建时额外生成目录森林的 Euler 序（`tin`/`tout`/`euler`），用于 O(1) 判断子树范围。
- 频繁变更合并后按根分片重建：只有内容哈希变化的分片重建并写盘，未变化分片直接复用旧对象。

## 恢复与一致性

缓存仅用于加速启动，恢复后后台重新校验文件系统。USN 连续读取必须验证 Journal ID 和
可用 USN 范围，发现断档立即重建。持久化快照只在完整提交后替换旧文件；缓存损坏应丢弃并重建。
新增目录、移动目录、重解析点、磁盘断开和通知溢出不可被当作“没有变化”。

跨重启连续恢复：成功发布后把每个卷的 `journal_id`、`next_usn` 与范围内记录编码进
`files.usn`（带魔数与版本）。下次启动若检查点仍然有效，直接从记录集恢复并只回放增量 USN，
不再枚举 MFT；检查点失效或文件损坏时回退到完整枚举。

## 当前实现与剩余模块

M1–M6 均已落地。M2 的目录路径已验证，NTFS 路径已编译，MFT 记录解析、Journal 失效判定与
跨重启恢复有测试，其中特权卷用例只在具备权限的令牌下运行。M5 已完成 Debug 测试与合成基准。
M6 独立特权索引服务已实现，未安装时自动降级为目录采集，不要求提权 UI。

- `core/index/file_index`：名称池、父目录序号、字符倒排、前缀二分、Top-K 最差堆、目录 Euler 序；
  一般字符使用 UTF-8 匹配，已归一的 ASCII 名称有等价快速匹配分支。
- `platform/windows/file_catalog`：按卷复用 MFT 目录关系，USN 更新内存记录；
  目录路径先建立 `ReadDirectoryChangesW` 通知再扫描，不跟随目录重解析点；文件重解析点只收集名称。
  记录以 `(file, parent, name)` 为键，因此同一文件的多个硬链接可共存；首次枚举后通过
  `FindFirstFileNameW` 补齐 MFT 未返回的硬链接。
- `services/file_index_service`：一个低优先级索引线程，250 ms 合并变化，按根分片原子发布；
  每个分片独立缓存为 `files.db.<hash>.shard`，只有对象变化的分片才重写，失效分片会被清理。
- `apps/index_service`：可选的 LocalSystem 服务，通过受限命名管道提供 MFT/USN 采集。
  管道拒绝远程客户端，服务端在客户端模拟令牌下校验每个根目录的列表权限，只返回调用方本就可读的目录。
- `SearchCoordinator`：应用与 L2 先出批次，再查询文件快照；最终批次只由最后一个来源发出。
- 快照发布后合并调度 UI 刷新当前查询；取消/收起/空输入不会被重新唤起。
- `AppServices`：尊重 `enable_file_index`，默认目录加配置目录；配置目录去重后后台采集。
- 排除应用自身数据根目录，过滤其扫描条目和目录通知，避免缓存写入触发重复建库；
  缓存恢复同时校验排除范围，不短暂发布旧缓存中的内部文件。

剩余风险：特权卷与独立索引服务尚未在管理员宿主上做端到端实测；分片粒度是「一个根目录」，
单个超大目录内的频繁变化仍会重建该分片。

本机最新 Debug 启动烟测：普通权限目录后端（`ntfs_volumes=0`）发布 197,733 条元数据 / 5 个分片，
索引自有分配 30,964,729 字节，后台采集与构建日志耗时 3,402 ms；二次启动仅重写发生变化的分片。
烟测验证了实际配置的启动、快照发布与缓存文件，不包含本轮键盘交互或输入到显示的延迟测量。

## 测量与限制

2026-12-07，Intel i5-12600KF，MSVC Release，100 万合成文件名，12 组英文/中文前缀加编号与
扩展名，Top-20。每个词预热 5 次，记录 30 次，p50/p95 为排序样本索引 15/28。
数据集与命令可复现于 `tests/bench_file_index.cpp`：

```powershell
./scripts/build.ps1 -Config Release -SkipUi -WarningsAsErrors
# 在 MSVC 环境中构建这个非默认目标
cmake --build out/build/release --target spot_bench_files
./out/build/release/bin/spot_bench_files.exe 1000000
```

本次快照构建 848.715 ms，索引自有分配约 126.795 MiB；内存不包括进程运行库、MFT 采集记录、
构建暂存、并存的新旧快照或 UI。以下只统计内存查询，不包含目录扫描、磁盘建库、路径展开或 UI：

| 查询 | p50 / ms | p95 / ms |
| --- | ---: | ---: |
| `a` | 13.324 | 21.707 |
| `re` | 5.659 | 8.801 |
| `report` | 10.552 | 13.625 |
| `rprt` | 18.910 | 20.788 |
| `source project` | 9.827 | 11.887 |
| `报告` | 15.009 | 17.121 |
| `会议` | 4.430 | 7.385 |

首轮相同数据集 `rprt` p95 为 133.259 ms；缓存长度、子序列预筛、ASCII 快速分支后降至
20.788 ms（另一次采样为 17.727 ms）。结果校验和均为 3505040，另有随机数据与原匹配器穷举对照测试。
测试期间机器负载可能变化，这不是严格隔离的性能实验，不能外推到真实百万文件或所有机器。

该基准采集于路径分词与目录 Euler 序加入之前；这两项会改变索引内存占用与路径命中的排序，
基准数字需要在重新测量后才能继续引用。

## 官方依据

- [MFT 枚举](https://learn.microsoft.com/windows/win32/api/winioctl/ni-winioctl-fsctl_enum_usn_data)
- [USN 读取](https://learn.microsoft.com/windows/win32/api/winioctl/ni-winioctl-fsctl_read_usn_journal)
- [目录通知](https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-readdirectorychangesw)
- [Invariant 大小写映射](https://learn.microsoft.com/windows/win32/api/winnls/nf-winnls-lcmapstringex)
