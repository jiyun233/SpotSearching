#include "shell_common.h"

#include "window_utils.h"

#include <microsoft.ui.xaml.window.h>

namespace SpotSearching {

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

} // namespace SpotSearching
