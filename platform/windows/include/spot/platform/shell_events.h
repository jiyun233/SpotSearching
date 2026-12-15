#ifndef SPOT_PLATFORM_SHELL_EVENTS_H
#define SPOT_PLATFORM_SHELL_EVENTS_H

#include <functional>
#include <memory>
#include <string>
#include <string_view>

/*
 * 托盘图标 + 全局快捷键。
 *
 * 内部跑一个独立线程（隐藏窗口 + 消息循环）：
 *   - WM_HOTKEY 只会投递到注册它的线程，所以 RegisterHotKey 必须在该线程调用；
 *   - 托盘回调同样发到这个窗口。
 * 所有回调都在该消息线程触发，调用方必须自己切回 UI 线程（DispatcherQueue）。
 */
namespace spot::platform {

/* 修饰键位掩码，避免把 windows.h 的 MOD_* 泄漏到上层头文件。 */
enum HotkeyModifier : unsigned {
    kHotkeyCtrl = 1u << 0,
    kHotkeyAlt = 1u << 1,
    kHotkeyShift = 1u << 2,
    kHotkeyWin = 1u << 3,
};

struct HotkeySpec {
    unsigned modifiers = 0;
    unsigned virtual_key = 0;

    /* 至少一个修饰键 + 一个主键才算有效，避免把单个字符注册成全局热键。 */
    bool valid() const noexcept {
        return modifiers != 0 && virtual_key != 0;
    }
};

/* "Ctrl+Alt+Space" / "ctrl + alt + space" → spec；无法识别时返回无效 spec。 */
HotkeySpec ParseHotkey(std::wstring_view text);

/* 规范化为 "Ctrl+Alt+Space" 形式，用于写回配置与界面显示。 */
std::wstring FormatHotkey(HotkeySpec spec);

struct TrayText {
    std::wstring tooltip;
    std::wstring open_settings;
    std::wstring exit;
};

class ShellEvents {
  public:
    using Callback = std::function<void()>;

    ShellEvents();
    ~ShellEvents();

    ShellEvents(const ShellEvents&) = delete;
    ShellEvents& operator=(const ShellEvents&) = delete;

    /* 快捷键注册失败不影响托盘；返回 true 表示快捷键可用。 */
    bool Start(HotkeySpec hotkey, TrayText text, Callback on_show_launcher, Callback on_open_settings,
               Callback on_exit);

    /* 二次启动时请求已有进程显示 Launcher，短暂等待其消息窗口就绪。 */
    static bool RequestLauncherActivation();

    /* 等待消息线程完成换绑；注册冲突时保留之前的快捷键。 */
    bool UpdateHotkey(HotkeySpec hotkey);

    void UpdateTrayText(TrayText text);

    /* 托盘气泡通知；消息线程未就绪或托盘不可用时静默忽略。 */
    void ShowNotification(std::wstring title, std::wstring text);

    /* 幂等；会摘掉托盘图标并退出消息线程。 */
    void Stop();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace spot::platform

#endif // SPOT_PLATFORM_SHELL_EVENTS_H
