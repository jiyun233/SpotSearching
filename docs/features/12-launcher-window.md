# F13 Launcher 窗口

**状态**：部分完成 · 对应清单：[todolist](../planning/todolist.md#f13-launcher-窗口-)

## 结构

Spotlight 风格：**无标题栏的浮动面板，只有一个搜索框 + 结果列表**。

`apps/launcher/xaml/LauncherWindow.xaml`（运行时载入）：

```
搜索行                          Border(58 高, 15 圆角, ControlFillColorSecondaryBrush)，无描边
  QueryGlow                     聚焦时淡入的填充高光（Opacity 0↔0.45，同样无描边）
  FontIcon(E721) + QueryBox     TextChanged → OnQueryTextChanged
ResultsSeparator                搜索框与结果之间的发丝分隔线（有结果才出现）
ResultsList                     ListView，ItemContainerTransitions = AddDeleteThemeTransition
EmptyState / EmptyStateText     空态（图标 + 文案，出现时淡入）
FooterHint                      "↵ 打开 · Esc 关闭"，有结果时显示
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
- 行布局对齐 Spotlight：左 32×32 图标、中间标题 + 副标题、右侧来源标签（"快速"/"索引"）；
- 输入/失焦时 `acrylic_config_.IsInputActive()` 跟着变，窗口不活跃时着色更淡；
- 按主显示器工作区水平居中、位于上方约 1/4 处。

## 动效

| 场景 | 实现 |
| --- | --- |
| 面板出现 | `CompositeTransform`：缩放 0.985→1、上移 6→0，160 ms `CubicEase(EaseOut)`；透明度在 110 ms 内恢复，锚点 (0.5, 0.1)，显示前准备首帧 |
| 面板收起 | 从当前透明度淡出、缩放至 0.995，90 ms；`Storyboard.Completed` 里才真正 `AppWindow.Hide()`，随后清空查询和结果 |
| 结果增删 | `AddDeleteThemeTransition`（ListView `ItemContainerTransitions`） |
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
                       → DispatcherQueue.TryEnqueue → RenderItems
```

- 结果条目在代码里构建 `ListViewItem + StackPanel(图标 + 标题/副标题·来源)`，
  不使用 `DataTemplate + x:Bind`，以避免引入 IDL runtimeclass（P6 再评估）。
- 打开成功后：`OpenWithShell(target)` → `AppServices::RecordInvocation(query, item)` 写回 L0 缓存 → `Hide()`。

## 键盘与显示策略

| 触发 | 行为 |
| --- | --- |
| 全局快捷键（默认 `Ctrl+Alt+Space`） | `Show()`：显示、激活、聚焦并全选输入框，播放入场动效 |
| Enter | 打开当前选中项，然后 `Hide()` |
| ↑ / ↓ | ViewModel 移动选中，同步 `SelectedIndex` |
| Esc | `Hide()`：隐藏并清空输入、复位结果 |
| 窗口失焦（`Window.Activated → Deactivated`） | `Hide()`，与 Spotlight 一致 |

托盘双击 / 托盘菜单「打开设置」由 `platform::ShellEvents` 转到 App，再决定显示 Launcher 还是设置窗口。

## 已知限制

- 条目已有 32×32 Shell 图标（F16），但没有文件内容预览。
- 中文分词依赖 FTS5 `unicode61`，词中间的字命中不到（F18 再评估）。
- 二次启动不会激活已有实例，直接退出（F15 待办）。

## 待办（F15 窗口行为）

- [ ] 重复启动时激活已有窗口（枚举 + `SetForegroundWindow`，处理前台锁失败）
