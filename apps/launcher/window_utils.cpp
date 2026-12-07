#include "shell_common.h"

#include "window_utils.h"

#include <dwmapi.h>
#include <microsoft.ui.xaml.window.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>

#include <winternl.h>

namespace SpotSearching {
namespace {

/* DWM 圆角优先级在 SDK 头里可能还没定义，按文档的枚举值直接用。 */
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwaBorderColor = 34;
/* DWMWA_COLOR_NONE：明确告诉 DWM 不要画边框。 */
constexpr DWORD kDwmColorNone = 0xFFFFFFFE;
constexpr int kDwmwcpRound = 2;
constexpr DWORD kWindows11Build = 22000;

} // namespace

HWND WindowHandleOf(winrt::Microsoft::UI::Xaml::Window const& window) {
    HWND handle = nullptr;
    if (auto native = window.try_as<::IWindowNative>()) {
        (void)native->get_WindowHandle(&handle);
    }
    return handle;
}

void ForceForeground(HWND window) {
    if (window == nullptr) {
        return;
    }
    if (GetForegroundWindow() == window) {
        return;
    }

    const HWND foreground = GetForegroundWindow();
    const DWORD foreground_thread = foreground != nullptr ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD current_thread = GetCurrentThreadId();
    const bool attached = foreground_thread != 0 && foreground_thread != current_thread &&
                          AttachThreadInput(foreground_thread, current_thread, TRUE) != FALSE;

    BringWindowToTop(window);
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
    SetFocus(window);

    if (attached) {
        AttachThreadInput(foreground_thread, current_thread, FALSE);
    }
}

bool IsWindows11OrGreater() {
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    static const auto rtl_get_version =
        reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));

    if (rtl_get_version == nullptr) {
        return false;
    }

    RTL_OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (rtl_get_version(&info) != 0) {
        return false;
    }
    return info.dwMajorVersion >= 10 && info.dwBuildNumber >= kWindows11Build;
}

void ApplyRoundedCorners(HWND window) {
    if (window == nullptr || !IsWindows11OrGreater()) {
        return;
    }
    const int preference = kDwmwcpRound;
    (void)DwmSetWindowAttribute(window, kDwmwaWindowCornerPreference, &preference, sizeof(preference));
}

void RemoveWindowBorder(HWND window) {
    if (window == nullptr || !IsWindows11OrGreater()) {
        return;
    }
    const DWORD color = kDwmColorNone;
    (void)DwmSetWindowAttribute(window, kDwmwaBorderColor, &color, sizeof(color));
}

int ScaleForDpi(HWND window, int dip) {
    if (window == nullptr) {
        return dip;
    }
    const UINT dpi = GetDpiForWindow(window);
    if (dpi == 0) {
        return dip;
    }
    return static_cast<int>(static_cast<double>(dip) * static_cast<double>(dpi) / 96.0);
}

void ApplyRoundedWindowRegion(HWND window, int radius_dip) {
    if (window == nullptr) {
        return;
    }

    RECT rect{};
    if (!GetWindowRect(window, &rect)) {
        return;
    }
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) {
        return;
    }

    const int diameter = ScaleForDpi(window, radius_dip) * 2;
    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, diameter, diameter);
    if (region == nullptr) {
        return;
    }
    /* 成功后区域归系统所有，不能自己 DeleteObject。 */
    if (SetWindowRgn(window, region, TRUE) == 0) {
        DeleteObject(region);
    }
}

bool TryApplyBackdrop(winrt::Microsoft::UI::Xaml::Window const& window, bool acrylic) {
    if (!window || !IsWindows11OrGreater()) {
        return false;
    }
    try {
        if (acrylic) {
            window.SystemBackdrop(winrt::Microsoft::UI::Xaml::Media::DesktopAcrylicBackdrop{});
        } else {
            window.SystemBackdrop(winrt::Microsoft::UI::Xaml::Media::MicaBackdrop{});
        }
        return true;
    } catch (winrt::hresult_error const&) {
        return false;
    }
}

} // namespace SpotSearching
