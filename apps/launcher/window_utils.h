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

/* Windows 11（build 22000）起才有 Mica/Acrylic 材质与 DWM 圆角。 */
bool IsWindows11OrGreater();

/* Win11 圆角；低版本系统上是无害的空操作。 */
void ApplyRoundedCorners(HWND window);

/* DIP → 物理像素：AppWindow.Resize 用的是物理像素，125%/150% 缩放下必须换算。 */
int ScaleForDpi(HWND window, int dip);

/* 无边框窗口的圆角：DWM 圆角只对有边框窗口生效，这里用窗口区域裁剪兜底。 */
void ApplyRoundedWindowRegion(HWND window, int radius_dip);

/*
 * 去掉 Win11 给顶层窗口自动加的 1px 边框（DWMWA_BORDER_COLOR = DWMWA_COLOR_NONE）。
 * 亚克力面板上这条线会呈现为"白边"，Spotlight 风格的浮层不需要它。
 */
void RemoveWindowBorder(HWND window);

/*
 * 给窗口挂系统材质：acrylic=true 用桌面亚克力（搜索面板），false 用 Mica（设置窗口）。
 * 系统不支持或材质初始化失败时返回 false，调用方需要改回不透明底色。
 */
bool TryApplyBackdrop(winrt::Microsoft::UI::Xaml::Window const& window, bool acrylic);

} // namespace SpotSearching
