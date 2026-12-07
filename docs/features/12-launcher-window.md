# F13 Launcher 窗口

**状态**：部分完成 · 对应清单：[todolist](../planning/todolist.md#f13-launcher-窗口-)

## 结构

`apps/launcher/LauncherWindow.xaml`（4 行 Grid）：

```
Headline               资源：Launcher.Headline
QueryBox               TextBox，TextChanged → OnQueryTextChanged
ResultsList / EmptyState  ListView + 空态提示
StatusText | ManageButton  状态/结果数 + 打开管理窗口
```

窗口在代码中 `Resize(720×480)`，启动即聚焦输入框。

## 数据流

```
TextBox.TextChanged
   → LauncherViewModel::OnQueryChanged(wstring)
       → UTF-8 → SearchCoordinator::Submit
           → (L0 同步) / (L1 worker)
               → ViewModel::ApplyBatch（按 query_id 合并、排序、钳制选中）
                   → UpdateHandler(items, final)
                       → DispatcherQueue.TryEnqueue → RenderItems / UpdateStatus
```

- 结果条目在代码里构建 `ListViewItem + StackPanel(标题/副标题·来源)`，
  不使用 `DataTemplate + x:Bind`，以避免引入 IDL runtimeclass（P6 再评估）。
- 打开成功后：`OpenWithShell(target)` → `AppServices::RecordInvocation(query, item)` 写回 L0 缓存 → `Close()`。

## 键盘

| 键 | 行为 |
| --- | --- |
| Enter | 打开当前选中项 |
| ↑ / ↓ | ViewModel 移动选中，同步 `SelectedIndex` |
| Esc | 关闭窗口 |

## 已知限制

- L1 索引当前为空（F16 未实现），因此只有 L0 与空结果两种表现。
- 没有全局快捷键、失焦隐藏、透明背景（F15/F22）。
- 条目无图标、无文件预览。
- 关闭最后一个窗口即退出进程；托盘常驻策略未定（F15）。

## 待办（F15 窗口行为）

- [ ] `Alt+Space` 注册/注销与冲突提示（`RegisterHotKey` + 消息窗口）
- [ ] 重复启动时激活已有窗口（枚举 + `SetForegroundWindow`，处理前台锁失败）
- [ ] 失焦自动隐藏与再次唤起时清空输入 / 保留上次选中
- [ ] 关闭行为改为隐藏到托盘（需要托盘图标与生命周期设计）
- [ ] 结果条目改为模板 + 图标（F16 提供数据后）
