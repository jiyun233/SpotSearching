# F13 Launcher 窗口

**状态**：部分完成 · 对应清单：[todolist](../planning/todolist.md#f13-launcher-窗口-)

## 结构

Spotlight 风格：**无标题栏的浮动面板，只有一个搜索框 + 结果列表**。

`apps/launcher/xaml/LauncherWindow.xaml`（运行时载入）：

```
Border                          圆角搜索表面（ControlFillColorDefaultBrush + 1px 描边）
  FontIcon(E721)                搜索图标
  QueryBox                      TextBox，TextChanged → OnQueryTextChanged
ResultsList                     ListView，ItemContainerTransitions = AddDeleteThemeTransition
EmptyState / EmptyStateText     空态（图标 + 文案，仅在输入过内容时出现）
FooterHint                      "↵ 打开 · Esc 关闭"，有结果时显示
```

窗口在代码里配置（`LauncherWindow::ApplyChrome` / `ApplyTheme` / `BuildMotion`）：

- 尺寸按 DIP 描述，`ScaleForDpi` 换算成物理像素后 `AppWindow.Resize(680×420)`；
  `OverlappedPresenter.SetBorderAndTitleBar(false, false)` 去掉标题栏与边框；
- 材质：`Window.SystemBackdrop = DesktopAcrylicBackdrop`（桌面亚克力），根元素保持 `Transparent`；
- 圆角：无边框窗口拿不到 DWM 圆角，改用 `SetWindowRgn(CreateRoundRectRgn)` 按 14 DIP 裁剪整窗；
- 主题：`RequestedTheme` 跟随配置（跟随系统/浅色/深色），所有颜色用 WinUI 主题资源，
  切换时无需重建界面；系统不支持材质时回退为不透明底色；
- 动效：面板出现时整体淡入（0→1）+ 上浮（12→0），220 ms `CubicEase(EaseOut)`；
  结果增删由 `AddDeleteThemeTransition` 负责，条目是 10 DIP 圆角胶囊（悬停/选中都是圆角高亮）；
- 按主显示器工作区水平居中、位于上方约 1/4 处。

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
