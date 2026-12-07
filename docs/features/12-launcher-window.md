# F13 Launcher 窗口

**状态**：部分完成 · 对应清单：[todolist](../planning/todolist.md#f13-launcher-窗口-)

## 结构

Spotlight 风格：**无标题栏的浮动面板，只有一个搜索框 + 结果列表**。

`apps/launcher/xaml/LauncherWindow.xaml`（运行时载入）：

```
QueryBox                 TextBox，TextChanged → OnQueryTextChanged
ResultsList / EmptyState ListView + 空态提示（仅在输入过内容时出现）
```

窗口在代码里配置（`LauncherWindow::ApplyChrome`）：

- `AppWindow.Resize(680×420)`，`OverlappedPresenter.SetBorderAndTitleBar(false, false)`，
  关闭缩放/最大化/最小化，形成无边框面板；
- 按主显示器工作区水平居中、位于上方约 1/4 处；
- 面板深色（`#F01B1B1B`，强制 Dark 主题），并覆盖 `TextControl*Border*` 资源去掉
  TextBox 自带边框与聚焦下划线，只留文字输入。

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

- 结果条目在代码里构建 `ListViewItem + StackPanel(标题/副标题·来源)`，
  不使用 `DataTemplate + x:Bind`，以避免引入 IDL runtimeclass（P6 再评估）。
- 打开成功后：`OpenWithShell(target)` → `AppServices::RecordInvocation(query, item)` 写回 L0 缓存 → `Hide()`。

## 键盘与显示策略

| 触发 | 行为 |
| --- | --- |
| 全局快捷键（默认 `Ctrl+Alt+Space`） | `Show()`：显示、激活、聚焦并全选输入框 |
| Enter | 打开当前选中项，然后 `Hide()` |
| ↑ / ↓ | ViewModel 移动选中，同步 `SelectedIndex` |
| Esc | `Hide()`：隐藏并清空输入、复位结果 |
| 窗口失焦（`Window.Activated → Deactivated`） | `Hide()`，与 Spotlight 一致 |

托盘双击 / 托盘菜单「打开设置」由 `platform::ShellEvents` 转到 App，再决定显示 Launcher 还是设置窗口。

## 已知限制

- L1 索引当前为空（F16 未实现），因此只有 L0 与空结果两种表现。
- 外观是深色纯色面板，没有真正的毛玻璃/圆角（`DesktopAcrylicBackdrop` + DWM 圆角留待 F22）。
- 条目无图标、无文件预览。
- 二次启动不会激活已有实例，直接退出（F15 待办）。

## 待办（F15 窗口行为）

- [ ] 重复启动时激活已有窗口（枚举 + `SetForegroundWindow`，处理前台锁失败）
- [ ] 结果条目改为模板 + 图标（F16 提供数据后）
