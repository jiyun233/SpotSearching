#pragma once

#include <windows.h>

#include <winrt/Microsoft.UI.Xaml.h>

namespace SpotSearching {

/* XAML Window 对应的顶层 HWND（通过 IWindowNative）。找不到时返回 nullptr。 */
HWND WindowHandleOf(winrt::Microsoft::UI::Xaml::Window const& window);

/*
 * 把窗口强制带到前台。
 *
 * 全局快捷键/托盘回调是异步切到 UI 线程的，等真正显示时 Windows 的"前台许可"已经过期，
 * 单纯 Activate() 只会闪烁任务栏。这里用 AttachThreadInput 临时并入前台线程输入队列，
 * 再 SetForegroundWindow，是 Win32 下最稳定的绕过前台锁的做法。
 */
void ForceForeground(HWND window);

} // namespace SpotSearching
