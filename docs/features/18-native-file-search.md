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
   此模块独立交付；未实现前普通权限实际使用目录路径，不要求用户以管理员运行 UI。

## 检索契约

- 搜索仅访问已发布的内存快照，不打开文件、不读取 Shell 属性、不访问 SQLite。
- 字符倒排只是无漏召回的必要条件过滤；最终调用核心匹配器检查字符顺序与质量。
- 短词优先访问前缀范围；只有能证明现有 Top-K 的质量高于剩余候选上界时才提前结束。
- 多词逐词匹配名称并取平均质量；不是编辑距离纠错或拼音搜索。
- 首版以文件名为检索字段，完整路径用于展示/打开；路径分词检索单列待办。
- 目录父子结构避免为每条文件重复存储完整路径；仅为 Top-K 展开路径。
- 频繁变更合并后构建快照；大盘快照重建与写入成本必须基准验证，后续按数据决定分片/增量压实。

## 恢复与一致性

缓存仅用于加速启动，恢复后后台重新校验文件系统。USN 连续读取必须验证 Journal ID 和
可用 USN 范围，发现断档立即重建。持久化快照只在完整提交后替换旧文件；缓存损坏应丢弃并重建。
新增目录、移动目录、重解析点、磁盘断开和通知溢出不可被当作“没有变化”。

## 官方依据

- [MFT 枚举](https://learn.microsoft.com/windows/win32/api/winioctl/ni-winioctl-fsctl_enum_usn_data)
- [USN 读取](https://learn.microsoft.com/windows/win32/api/winioctl/ni-winioctl-fsctl_read_usn_journal)
- [目录通知](https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-readdirectorychangesw)
- [Invariant 大小写映射](https://learn.microsoft.com/windows/win32/api/winnls/nf-winnls-lcmapstringex)
