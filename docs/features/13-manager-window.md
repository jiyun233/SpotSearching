# F14 Manager 窗口

**状态**：常规、索引与搜索可用 · 对应清单：[todolist](../planning/todolist.md#f14-manager-窗口-)

## 结构

`apps/launcher/xaml/ManagerWindow.xaml`：根 `Grid` 两行 —— 自定义标题栏拖动区 + `NavigationView`：

```
TitleBarDragArea / AppTitle   44 DIP 拖动区（ExtendsContentIntoTitleBar 后由 SetTitleBar 接管）
NavigationView                Left 模式、无返回键、透明背景、SymbolIcon 导航图标
PageHost                      StackPanel（MaxWidth 820）：标题 + 描述 + 卡片 + 占位
```

「常规」页有两张卡片：

```
全局快捷键   HotkeyLabel / HotkeyHint / HotkeyBox / HotkeySaveButton（AccentButtonStyle）/ HotkeyStatus
主题         ThemeLabel / ThemeHint / ThemeBox（ComboBox：跟随系统 / 浅色 / 深色）
```

- 打开该页时从 `spot_config.hotkey` 读取并按规范写法回填（如 `Ctrl+Alt+Space`）；
- 保存时 `AppServices::ApplyHotkey()`：解析 → `ShellEvents::UpdateHotkey` 注册 → 成功后才写配置；
  消息线程返回实际注册结果，新键注册成功后才注销旧键。解析失败或注册冲突时保留旧值，并显示 `Manager.general.Hotkey.Invalid`；
- 主题下拉框选中后调用 `AppServices::ApplyTheme()`：写 `spot_config.theme` → 保存 →
  触发外壳的 `theme_changed_` 回调 → App 把新主题应用到所有窗口（Launcher 常驻，所以也要一起刷）；
- 「索引」页显示默认目录、自定义目录、快照条目数和当前状态，支持暂停、恢复和重建。通过系统目录选择器添加自定义目录，选择现有条目后可以从索引范围移除。
- 「搜索」页支持设置 1 到 200 项结果的总上限，确认保存后立即生效。
- 目录和结果上限变更先在后台保存配置，保存成功后才更新运行状态。索引范围缩小时立即丢弃旧文件快照，后台重新构建。
- 其余分区仍显示 `PagePlaceholder`。

## 外观与动效

- 材质：`Window.SystemBackdrop = MicaBackdrop`，根元素 `Transparent`，Mica 一直铺到标题栏；
- 圆角：`DwmSetWindowAttribute(DWMWA_WINDOW_CORNER_PREFERENCE, ROUND)`；
- 标题栏：`ExtendsContentIntoTitleBar(true)` + `SetTitleBar(TitleBarDragArea)`，
  标题按钮保持系统绘制（跟随系统主题，避免浅色/深色下按钮看不见）；
- 卡片：`CardBackgroundFillColorDefaultBrush` + `CardStrokeColorDefaultBrush` + 8 DIP 圆角；
- 动效：切换分区时 `PageHost` 淡入（0→1）+ 上浮（10→0），200 ms `CubicEase(EaseOut)`，跟随 Windows 动画设置；
- 尺寸 980×700 DIP，`ScaleForDpi` 换算后 Resize（高 DPI 下不换算会裁掉右侧内容）。

## 本地化规则

- 菜单项文案：`Nav.<Tag>`（例如 `Nav.websearch`），启动时由 `ApplyLocalizedNavigation()` 填充。
  之所以不在 XAML 写 `x:Uid`，是为了让"文案来源"与 `Strings` 单一化。
- 分区内容：`Manager.<Tag>.Title` 与 `Manager.<Tag>.Description`。
- 常规页控件：`Manager.general.Hotkey.*` 与 `Manager.general.Theme.*`。
- `PagePlaceholder` 统一显示 `Manager.Placeholder`，明确当前是占位。

## 与 Launcher 的关系

- 同进程、独立顶层窗口；由 App 按需创建并缓存引用（启动时自动打开一次）。
- 关闭只销毁窗口，应用继续驻留托盘；从托盘菜单「打开设置」会重建窗口。
- 打开设置时若 Launcher 可见会先隐藏，避免两个窗口叠在一起。

## 待办

- 其余八个分区的真实控件（F20），每个分区对应一组配置字段（见 F08 schema）。
- 错误码 → 文案映射与内联校验提示。
- 配置保存后的热生效（F21）。
- 导航状态记忆与多显示器位置恢复（P6 之后）。

## 为什么先不做页面拆分

WinUI 3 的 XAML 编译与资源（`.xbf`/PRI）对目录和项目结构敏感，当前所有布局都放在
`apps/launcher/xaml/` 并由运行时载入，降低 XamlTypeInfo 与资源定位风险。
等分区控件成型后再评估拆分为 UserControl。
