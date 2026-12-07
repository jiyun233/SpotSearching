# F14 Manager 窗口

**状态**：骨架完成 · 对应清单：[todolist](../planning/todolist.md#f14-manager-窗口-)

## 结构

`apps/launcher/xaml/ManagerWindow.xaml`：`NavigationView`（左侧）+ `ScrollViewer`（右侧内容）：

```
菜单项（Tag）        general / indexing / search / ai / websearch / plugins / appearance / language / advanced
右侧内容            PageTitle / PageDescription / GeneralPanel（常规页真实控件） / PagePlaceholder
```

「常规」页已接入全局快捷键：

```
HotkeyLabel / HotkeyBox / HotkeySaveButton / HotkeyHint / HotkeyStatus
```

- 打开该页时从 `spot_config.hotkey` 读取并按规范写法回填（如 `Ctrl+Alt+Space`）；
- 保存时 `AppServices::ApplyHotkey()`：解析 → `ShellEvents::UpdateHotkey` 注册 → 成功后才写配置；
  解析失败或注册被占用则保留原值并显示 `Manager.general.Hotkey.Invalid`；
- 其余分区仍显示 `PagePlaceholder`。

## 本地化规则

- 菜单项文案：`Nav.<Tag>`（例如 `Nav.websearch`），启动时由 `ApplyLocalizedNavigation()` 填充。
  之所以不在 XAML 写 `x:Uid`，是为了让"文案来源"与 `Strings` 单一化。
- 分区内容：`Manager.<Tag>.Title` 与 `Manager.<Tag>.Description`。
- `PagePlaceholder` 统一显示 `Manager.Placeholder`，明确当前是占位。

## 与 Launcher 的关系

- 同进程、独立顶层窗口；由 App 按需创建并缓存引用（启动时自动打开一次）。
- 关闭只销毁窗口，应用继续驻留托盘；从托盘菜单「打开设置」会重建窗口。
- 打开设置时若 Launcher 可见会先隐藏，避免两个窗口叠在一起。
- 窗口尺寸 960×640，主题跟随应用。

## 待办

- 九个分区的真实控件（F20），每个分区对应一组配置字段（见 F08 schema）。
- 错误码 → 文案映射与内联校验提示。
- 配置保存后的热生效（F21）。
- 导航状态记忆与多显示器位置恢复（P6 之后）。

## 为什么先不做页面拆分

WinUI 3 的 XAML 编译与资源（`.xbf`/PRI）对目录和项目结构敏感，当前所有布局都放在
`apps/launcher/xaml/` 并由运行时载入，降低 XamlTypeInfo 与资源定位风险。
等分区控件成型后再评估拆分为 UserControl。
