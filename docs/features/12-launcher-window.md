# F13 Launcher 窗口

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f13-launcher-窗口-x)

## 结构

Spotlight 风格：**无标题栏的浮动面板，由搜索框和分类图标网格组成**。

`apps/launcher/xaml/LauncherWindow.xaml`（运行时载入）：

```
搜索行                          Border(58 高, 15 圆角, ControlFillColorSecondaryBrush)，无描边
  QueryGlow                     聚焦时淡入的填充高光（Opacity 0↔0.45，同样无描边）
  FontIcon(E721) + QueryBox     TextChanged → OnQueryTextChanged
  SearchProgress                AI/网络搜索等待最终批次时的进度环（默认折叠）
ResultsSeparator                搜索框与结果之间的发丝分隔线（有结果才出现）
ResultsScroll / ResultSections  可滚动结果区，按类别堆叠六列 Grid
EmptyState / EmptyStateText     空态（图标 + 文案，出现时淡入）
FooterHint                      方向键、回车、Esc 提示，有结果时显示
```

窗口在代码里配置（`LauncherWindow::ApplyChrome` / `ApplyTheme` / `BuildMotion`）：

- 尺寸按 DIP 描述，`ScaleForDpi` 换算成物理像素后 `AppWindow.Resize(680×420)`；
  `OverlappedPresenter.SetBorderAndTitleBar(false, false)` 去掉标题栏与边框；
- 材质：**`DesktopAcrylicController`（`DesktopAcrylicKind::Thin`）**，TintOpacity / LuminosityOpacity /
  TintColor 按主题调（深色 0.45/0.72，浅色 0.55/0.85），比内置 `DesktopAcrylicBackdrop` 更透；
  控制器不可用时退回 XAML 内置亚克力，再不行退不透明底色；
- 边框与圆角：在 Presenter 与材质初始化后，清理 Win32 标题栏、粗边框和扩展边缘样式，
  并用 `DWMWA_BORDER_COLOR = DWMWA_COLOR_NONE` 关闭 Win11 的 DWM 描边；
  然后用 `SetWindowRgn(CreateRoundRectRgn)` 按 14 DIP 裁剪整窗，面板本身不画描边；
- 主题：`RequestedTheme` 跟随配置；亚克力控制器的 `SystemBackdropConfiguration.Theme` 同步更新；
- 应用程序、文件、文件夹和其他结果从上到下排列。空类别隐藏，分区以细线隔开。48 DIP 图标居中放在 60 DIP 圆角方框中，方框下方显示最多两行名称，悬停可看完整路径；
- 输入/失焦时 `acrylic_config_.IsInputActive()` 跟着变，窗口不活跃时着色更淡；
- 按主显示器工作区水平居中、位于上方约 1/4 处。

## 搜索进度

搜索框右侧的 `ProgressRing` 由 `LauncherViewModel::searching()` 驱动：输入时置为等待，
收到最终批次（`is_final`）后清除；查询变化、窗口隐藏或重置时立即隐藏。两种查询会显示：

- 语义搜索已启用且以 `?` 或全角 `？` 开头，空态文案为「AI 正在挑选结果…」；
- 网络搜索已启用时的任意查询，空态文案为「正在搜索网络…」。

普通本地查询不显示进度环，避免毫秒级批次造成闪烁；`=` / `calc` 本地命令查询即使开启网络搜索也不显示网络进度环。

## 动效

| 场景 | 实现 |
| --- | --- |
| 面板出现 | `CompositeTransform`：缩放 0.985→1、上移 6→0，160 ms `CubicEase(EaseOut)`；透明度在 110 ms 内恢复，锚点 (0.5, 0.1)，显示前准备首帧 |
| 面板收起 | 从当前透明度淡出、缩放至 0.995，90 ms；`Storyboard.Completed` 里才真正 `AppWindow.Hide()`，随后清空查询和结果 |
| 结果选中 | 方框填充淡入（150 ms）和淡出（115 ms），快速切换时从当前透明度接续，图标位置固定。关闭系统动画时立即更新 |
| 搜索框聚焦 | `QueryGlow` 填充高光 0→0.45（160 ms），失焦 0.45→0（240 ms），不画描边 |
| 空态出现 | 空态面板 0→1 淡入（160 ms） |

`visible_` / `hiding_` 区分显示、退场和已隐藏。打断动画前保存当前透明度、缩放与位移，
反向切换从当前画面接续；重复唤起已显示的窗口只聚焦，不重播动画。退场期间保持内容与
亚克力着色，暂停命中测试并忽略异步结果渲染，隐藏后再清空。关闭系统动画时立即显示/隐藏。
窗口禁用 DWM 自动过渡，避免与自定义动效叠加。

窗口**从不销毁**：隐藏用 `AppWindow.Hide()`，唤起作用 `AppWindow.Show() + Activate() + 聚焦/全选`。
这样应用可以在没有可见窗口时继续驻留托盘。

## 数据流

```
TextBox.TextChanged
   → LauncherViewModel::OnQueryChanged(wstring)
       → UTF-8 → SearchCoordinator::Submit
           → (L0 同步) / (L1 worker)
               → ViewModel::ApplyBatch（按 query_id 合并、排序、钳制选中）
                   → UpdateHandler(items, final)
                       → 合并成一个低优先级 DispatcherQueue 回调
                           → 读取最新 Snapshot → RenderItems（分类网格，按 ID 复用图标单元）
                               → 独立图标池提取像素 → UI 回填当前路径对应的图标
```

- 分区与图标单元使用运行时 XAML 模板。每组按搜索相关度排列，同一 ID 复用控件。手动选中的条目只要仍在结果中，就在渐进批次更新后保留选中。
- 隐藏时用低优先级 UI 回调逐个预热图标单元（最多 20 个且不超过结果数配置），输入到来即停止；
  查询替换/窗口收起后回收图标单元，下次显示复用，避免首次按键承担控件激活开销。
- ViewModel 在输入/Reset 时推进代次，拒绝在途旧批次；合并排序后将总条数限制为 `maxResults`。
- UTF 转换与资源查找在 ViewModel 锁外执行，避免 UI 输入/重置等待文案加载。
- UI 回调只读取最新快照，不排入完整历史快照。打开操作使用当前已显示的条目，查询文字已变时
  暂不打开上一轮结果，避免后台批次先于界面刷新导致索引对应错位。
- 输入变更/收起时清除尚未开始的图标任务；在途图标完成后仅按当前目标路径回填，失效图标使用弱引用。
- Debug 构建启用调试日志，包含输入提交/结果渲染微秒数和后台图标提取毫秒数，
  用于区分 UI 绘制与 Shell 耗时，不记录查询文本；Release 保持 INFO 级别。
- `App::ExitApp` 先停止 Launcher 回填与图标池，再释放搜索服务和日志，避免后台工作越过日志生命周期。
- 打开成功后：`OpenWithShell(target)` → `AppServices::RecordInvocation(query, item)` 写回 L0 缓存 → `Hide()`。

## 键盘与显示策略

| 触发 | 行为 |
| --- | --- |
| 全局快捷键（默认 `Ctrl+Alt+Space`） | `Show()`：显示、激活、聚焦并全选输入框，播放入场动效 |
| Enter | 打开当前选中项，然后 `Hide()` |
| ↑ / ↓ | 在相邻网格行之间移动，跨分区时按列对齐，不足一行时选最后一项；移动后自动滚动 |
| ← / → | 搜索框编辑时移动光标，进入网格导航后在当前行内移动选中 |
| 单击 / 双击 | 单击选中图标，双击打开 |
| F3 / 预览按钮 | 切换选中文件的内容预览 |
| Esc | 有预览时返回结果，否则隐藏并清空输入 |
| 窗口失焦（`Window.Activated → Deactivated`） | `Hide()`，与 Spotlight 一致 |

托盘双击 / 托盘菜单「打开设置」由 `platform::ShellEvents` 转到 App，再决定显示 Launcher 还是设置窗口。

## 文件预览

选中文件后按 `F3` 或点「预览」查看内容。`Esc` 返回结果，`Enter` 打开源文件。
文本支持 UTF-8 和带 BOM 的 UTF-16，最多读 32 KiB，截断时显示提示。
PNG、JPEG、BMP 和 GIF 的文件上限是 8 MiB，显示时按需缩小至最长边 1024 像素。
同一时间最多运行一个预览任务。读取本地文件和检查图片尺寸在后台执行。
查询变化或窗口隐藏时，清除旧预览。同一查询收到新批次时保持预览稳定，返回结果后刷新列表。

## 已知限制

- Shell 图标请求 64×64 像素，网格按 48 DIP 显示。加载期间或提取失败时保留空方框。
- 文件名检索由 F18 的内存索引处理。

## 单实例 F15

入口在初始化 WinUI 前创建会话内命名互斥体。第二次运行只等待现有进程的托盘消息窗口就绪，
再投递唤起请求并退出。接收端沿用全局快捷键的 UI 回调来显示 Launcher 和聚焦搜索框，
转移前台许可失败时继续使用窗口自身的前台处理。主进程持有互斥体句柄直至退出，
异常结束时由系统回收。首次运行打开设置，已有进程收到重复启动请求时打开搜索面板。
