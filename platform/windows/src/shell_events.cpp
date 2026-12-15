#include "spot/platform/shell_events.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cwchar>
#include <cwctype>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "spot/common/log.h"

namespace spot::platform {
namespace {

/* Alternate IDs so a conflicting request leaves the old registration untouched. */
constexpr int kFirstHotkeyId = 0x5350;
constexpr int kSecondHotkeyId = 0x5351;
constexpr UINT kTrayCallbackMessage = WM_APP + 1;
constexpr UINT kUpdateHotkeyMessage = WM_APP + 2;
constexpr UINT kActivateLauncherMessage = WM_APP + 3;
constexpr UINT kUpdateTrayTextMessage = WM_APP + 4;
constexpr UINT kShowNotificationMessage = WM_APP + 5;
constexpr UINT kTrayIconId = 1;
constexpr wchar_t kWindowClassName[] = L"SpotSearching.ShellEvents.Window";

constexpr UINT kMenuOpenSettings = 1;
constexpr UINT kMenuExit = 2;

struct KeyName {
    const wchar_t* name;
    unsigned virtual_key;
};

constexpr KeyName kKeyNames[] = {
    {L"space", VK_SPACE}, {L"enter", VK_RETURN},  {L"return", VK_RETURN},  {L"tab", VK_TAB},
    {L"esc", VK_ESCAPE},  {L"escape", VK_ESCAPE}, {L"backspace", VK_BACK}, {L"delete", VK_DELETE},
    {L"del", VK_DELETE},  {L"insert", VK_INSERT}, {L"ins", VK_INSERT},     {L"home", VK_HOME},
    {L"end", VK_END},     {L"pageup", VK_PRIOR},  {L"pagedown", VK_NEXT},  {L"left", VK_LEFT},
    {L"right", VK_RIGHT}, {L"up", VK_UP},         {L"down", VK_DOWN},      {L",", VK_OEM_COMMA},
    {L"-", VK_OEM_MINUS}, {L".", VK_OEM_PERIOD},  {L"/", VK_OEM_2},        {L";", VK_OEM_1},
    {L"'", VK_OEM_7},     {L"[", VK_OEM_4},       {L"]", VK_OEM_6},        {L"\\", VK_OEM_5},
    {L"`", VK_OEM_3},
};

std::wstring ToLower(std::wstring_view text) {
    std::wstring result{text};
    std::transform(result.begin(), result.end(), result.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return result;
}

std::wstring_view Trim(std::wstring_view text) {
    const auto is_space = [](wchar_t ch) { return std::iswspace(ch) != 0; };
    while (!text.empty() && is_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

unsigned ParseKeyToken(std::wstring_view token) {
    if (token.empty()) {
        return 0;
    }
    if (token.size() == 1) {
        const wchar_t ch = token.front();
        if (ch >= L'a' && ch <= L'z') {
            return static_cast<unsigned>(L'A' + (ch - L'a'));
        }
        if (ch >= L'0' && ch <= L'9') {
            return static_cast<unsigned>(ch);
        }
    }
    /* F1..F24 */
    if (token.front() == L'f' && token.size() >= 2 && token.size() <= 3) {
        unsigned number = 0;
        for (std::size_t i = 1; i < token.size(); ++i) {
            if (token[i] < L'0' || token[i] > L'9') {
                number = 0;
                break;
            }
            number = number * 10 + static_cast<unsigned>(token[i] - L'0');
        }
        if (number >= 1 && number <= 24) {
            return VK_F1 + number - 1;
        }
    }
    for (const KeyName& entry : kKeyNames) {
        if (token == entry.name) {
            return entry.virtual_key;
        }
    }
    return 0;
}

std::wstring KeyTokenOf(unsigned virtual_key) {
    if (virtual_key >= L'A' && virtual_key <= L'Z') {
        return std::wstring(1, static_cast<wchar_t>(virtual_key));
    }
    if (virtual_key >= L'0' && virtual_key <= L'9') {
        return std::wstring(1, static_cast<wchar_t>(virtual_key));
    }
    if (virtual_key >= VK_F1 && virtual_key <= VK_F24) {
        return L"F" + std::to_wstring(virtual_key - VK_F1 + 1);
    }
    for (const KeyName& entry : kKeyNames) {
        if (virtual_key == entry.virtual_key) {
            std::wstring name{entry.name};
            /* 规范化显示：单词首字母大写。 */
            name[0] = static_cast<wchar_t>(std::towupper(name[0]));
            return name;
        }
    }
    return {};
}

UINT ToWin32Modifiers(unsigned modifiers) {
    UINT result = MOD_NOREPEAT;
    if ((modifiers & kHotkeyCtrl) != 0) {
        result |= MOD_CONTROL;
    }
    if ((modifiers & kHotkeyAlt) != 0) {
        result |= MOD_ALT;
    }
    if ((modifiers & kHotkeyShift) != 0) {
        result |= MOD_SHIFT;
    }
    if ((modifiers & kHotkeyWin) != 0) {
        result |= MOD_WIN;
    }
    return result;
}

} // namespace

HotkeySpec ParseHotkey(std::wstring_view text) {
    HotkeySpec spec;
    const std::wstring lowered = ToLower(text);

    std::size_t start = 0;
    while (start <= lowered.size()) {
        const std::size_t plus = lowered.find(L'+', start);
        const std::wstring_view token = Trim(
            std::wstring_view{lowered}.substr(start, plus == std::wstring::npos ? std::wstring::npos : plus - start));
        if (!token.empty()) {
            if (token == L"ctrl" || token == L"control") {
                spec.modifiers |= kHotkeyCtrl;
            } else if (token == L"alt") {
                spec.modifiers |= kHotkeyAlt;
            } else if (token == L"shift") {
                spec.modifiers |= kHotkeyShift;
            } else if (token == L"win" || token == L"windows" || token == L"meta") {
                spec.modifiers |= kHotkeyWin;
            } else {
                const unsigned key = ParseKeyToken(token);
                if (key == 0) {
                    return {};
                }
                if (spec.virtual_key != 0) {
                    return {}; /* 多个主键，非法 */
                }
                spec.virtual_key = key;
            }
        }
        if (plus == std::wstring::npos) {
            break;
        }
        start = plus + 1;
    }

    return spec.valid() ? spec : HotkeySpec{};
}

std::wstring FormatHotkey(HotkeySpec spec) {
    const std::wstring key = KeyTokenOf(spec.virtual_key);
    if (key.empty() || spec.modifiers == 0) {
        return {};
    }
    std::wstring text;
    const auto append = [&text](const wchar_t* part) {
        if (!text.empty()) {
            text += L'+';
        }
        text += part;
    };
    if ((spec.modifiers & kHotkeyCtrl) != 0) {
        append(L"Ctrl");
    }
    if ((spec.modifiers & kHotkeyAlt) != 0) {
        append(L"Alt");
    }
    if ((spec.modifiers & kHotkeyShift) != 0) {
        append(L"Shift");
    }
    if ((spec.modifiers & kHotkeyWin) != 0) {
        append(L"Win");
    }
    text += L'+';
    text += key;
    return text;
}

struct ShellEvents::Impl {
    using Callback = ShellEvents::Callback;

    bool Start(HotkeySpec hotkey, TrayText text, Callback on_show_launcher, Callback on_open_settings,
               Callback on_exit);
    bool UpdateHotkey(HotkeySpec hotkey);
    void UpdateTrayText(TrayText text);
    void ApplyTrayText();
    void ShowNotification(std::wstring title, std::wstring text);
    void ApplyNotification();
    void Stop();

    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);

    void Run();
    bool RegisterHotkey(HotkeySpec spec);
    void UnregisterHotkey();
    void AddTrayIcon();
    void RemoveTrayIcon();
    void ShowTrayMenu();

    HotkeySpec hotkey_{};
    int hotkey_id_ = kFirstHotkeyId;
    TrayText text_;
    std::optional<TrayText> pending_text_;
    std::optional<std::pair<std::wstring, std::wstring>> pending_notification_;
    Callback on_show_launcher_;
    Callback on_open_settings_;
    Callback on_exit_;

    std::thread thread_;
    std::mutex mutex_;
    HWND window_ = nullptr;
    HANDLE ready_event_ = nullptr;
    bool started_ = false;
    std::atomic<bool> hotkey_registered_{false};
    NOTIFYICONDATAW tray_{};
};

bool ShellEvents::Impl::Start(HotkeySpec hotkey, TrayText text, Callback on_show_launcher, Callback on_open_settings,
                              Callback on_exit) {
    if (started_) {
        return false;
    }

    hotkey_ = hotkey;
    text_ = std::move(text);
    on_show_launcher_ = std::move(on_show_launcher);
    on_open_settings_ = std::move(on_open_settings);
    on_exit_ = std::move(on_exit);

    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &Impl::WindowProc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = kWindowClassName;
    if (RegisterClassExW(&window_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        SPOT_LOG_ERROR("注册托盘消息窗口类失败（%lu）", GetLastError());
        return false;
    }

    ready_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (ready_event_ == nullptr) {
        return false;
    }

    started_ = true;
    thread_ = std::thread([this]() { Run(); });

    const DWORD waited = WaitForSingleObject(ready_event_, 5000);
    if (waited != WAIT_OBJECT_0) {
        SPOT_LOG_ERROR("托盘线程初始化超时");
    }
    return hotkey_registered_;
}

bool ShellEvents::Impl::UpdateHotkey(HotkeySpec hotkey) {
    if (!hotkey.valid()) {
        return false;
    }
    HWND window = nullptr;
    {
        const std::lock_guard lock(mutex_);
        window = window_;
    }
    if (window == nullptr) {
        return false;
    }
    /* The window procedure replies with the actual RegisterHotKey result. */
    return SendMessageW(window, kUpdateHotkeyMessage, static_cast<WPARAM>(hotkey.modifiers),
                        static_cast<LPARAM>(hotkey.virtual_key)) != FALSE;
}

void ShellEvents::Impl::UpdateTrayText(TrayText text) {
    const std::lock_guard lock(mutex_);
    if (window_ != nullptr) {
        pending_text_ = std::move(text);
        PostMessageW(window_, kUpdateTrayTextMessage, 0, 0);
    }
}

void ShellEvents::Impl::ApplyTrayText() {
    {
        const std::lock_guard lock(mutex_);
        if (!pending_text_) {
            return;
        }
        text_ = std::move(*pending_text_);
        pending_text_.reset();
    }
    if (tray_.hWnd != nullptr) {
        auto tooltip = tray_;
        tooltip.uFlags = NIF_TIP | NIF_SHOWTIP;
        wcsncpy_s(tooltip.szTip, text_.tooltip.c_str(), _TRUNCATE);
        Shell_NotifyIconW(NIM_MODIFY, &tooltip);
    }
}

void ShellEvents::Impl::ApplyNotification() {
    std::pair<std::wstring, std::wstring> notification;
    {
        const std::lock_guard lock(mutex_);
        if (!pending_notification_) {
            return;
        }
        notification = std::move(*pending_notification_);
        pending_notification_.reset();
    }
    if (tray_.hWnd == nullptr) {
        return;
    }
    auto data = tray_;
    data.uFlags = NIF_INFO;
    wcsncpy_s(data.szInfoTitle, notification.first.c_str(), _TRUNCATE);
    wcsncpy_s(data.szInfo, notification.second.c_str(), _TRUNCATE);
    data.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

void ShellEvents::Impl::ShowNotification(std::wstring title, std::wstring text) {
    const std::lock_guard lock(mutex_);
    if (window_ != nullptr) {
        pending_notification_ = std::make_pair(std::move(title), std::move(text));
        PostMessageW(window_, kShowNotificationMessage, 0, 0);
    }
}

void ShellEvents::Impl::Stop() {
    HWND window = nullptr;
    {
        const std::lock_guard lock(mutex_);
        window = window_;
    }
    if (window != nullptr) {
        PostMessageW(window, WM_CLOSE, 0, 0);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    if (ready_event_ != nullptr) {
        CloseHandle(ready_event_);
        ready_event_ = nullptr;
    }
    started_ = false;
}

void ShellEvents::Impl::Run() {
    HWND window = CreateWindowExW(0, kWindowClassName, L"SpotSearching", 0, 0, 0, 0, 0, nullptr, nullptr,
                                  GetModuleHandleW(nullptr), this);
    {
        const std::lock_guard lock(mutex_);
        window_ = window;
    }

    if (window == nullptr) {
        SetEvent(ready_event_);
        return;
    }
    RegisterHotkey(hotkey_);
    AddTrayIcon();
    SetEvent(ready_event_);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    RemoveTrayIcon();
    UnregisterHotkey();
    {
        const std::lock_guard lock(mutex_);
        window_ = nullptr;
    }
}

bool ShellEvents::Impl::RegisterHotkey(HotkeySpec spec) {
    if (!spec.valid()) {
        return false;
    }
    if (hotkey_registered_ && spec.modifiers == hotkey_.modifiers && spec.virtual_key == hotkey_.virtual_key) {
        return true;
    }
    const int next_id = hotkey_id_ == kFirstHotkeyId ? kSecondHotkeyId : kFirstHotkeyId;
    const UINT modifiers = ToWin32Modifiers(spec.modifiers);
    if (RegisterHotKey(window_, next_id, modifiers, spec.virtual_key) == FALSE) {
        SPOT_LOG_WARN("注册全局快捷键失败（可能已被其它程序占用）：0x%08lX", GetLastError());
        return false;
    }
    UnregisterHotkey();
    hotkey_id_ = next_id;
    hotkey_ = spec;
    hotkey_registered_ = true;
    return true;
}

void ShellEvents::Impl::UnregisterHotkey() {
    if (window_ == nullptr || !hotkey_registered_) {
        return;
    }
    UnregisterHotKey(window_, hotkey_id_);
    hotkey_registered_ = false;
}

void ShellEvents::Impl::AddTrayIcon() {
    tray_ = NOTIFYICONDATAW{};
    tray_.cbSize = sizeof(tray_);
    tray_.hWnd = window_;
    tray_.uID = kTrayIconId;
    tray_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    tray_.uCallbackMessage = kTrayCallbackMessage;
    tray_.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    if (!text_.tooltip.empty()) {
        wcsncpy_s(tray_.szTip, text_.tooltip.c_str(), _TRUNCATE);
    }
    if (Shell_NotifyIconW(NIM_ADD, &tray_) == FALSE) {
        /* 托盘不可用时降级为只有快捷键。 */
        SPOT_LOG_WARN("添加托盘图标失败（%lu）", GetLastError());
        tray_ = NOTIFYICONDATAW{};
    }
}

void ShellEvents::Impl::RemoveTrayIcon() {
    if (tray_.hWnd != nullptr) {
        Shell_NotifyIconW(NIM_DELETE, &tray_);
        tray_ = NOTIFYICONDATAW{};
    }
}

void ShellEvents::Impl::ShowTrayMenu() {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    AppendMenuW(menu, MF_STRING, kMenuOpenSettings, text_.open_settings.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuExit, text_.exit.c_str());

    POINT cursor{};
    GetCursorPos(&cursor);
    /* 菜单弹出前必须置前台，否则点击空白处菜单不会消失。 */
    SetForegroundWindow(window_);
    const UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, cursor.x, cursor.y, 0, window_, nullptr);
    DestroyMenu(menu);
    PostMessageW(window_, WM_NULL, 0, 0);

    if (command == kMenuOpenSettings && on_open_settings_) {
        on_open_settings_();
    } else if (command == kMenuExit && on_exit_) {
        on_exit_();
    }
}

LRESULT CALLBACK ShellEvents::Impl::WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));

    switch (message) {
    case WM_NCCREATE: {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return TRUE;
    }
    case WM_HOTKEY:
        if (self != nullptr && self->hotkey_registered_ && wparam == static_cast<WPARAM>(self->hotkey_id_) &&
            self->on_show_launcher_) {
            self->on_show_launcher_();
        }
        return 0;
    case kActivateLauncherMessage:
        if (self != nullptr && self->on_show_launcher_) {
            self->on_show_launcher_();
        }
        return 0;
    case kUpdateHotkeyMessage:
        return self != nullptr &&
               self->RegisterHotkey(HotkeySpec{static_cast<unsigned>(wparam), static_cast<unsigned>(lparam)});
    case kUpdateTrayTextMessage:
        if (self != nullptr) {
            self->ApplyTrayText();
        }
        return 0;
    case kShowNotificationMessage:
        if (self != nullptr) {
            self->ApplyNotification();
        }
        return 0;
    case kTrayCallbackMessage:
        if (self != nullptr) {
            switch (LOWORD(lparam)) {
            case WM_LBUTTONDBLCLK:
                if (self->on_show_launcher_) {
                    self->on_show_launcher_();
                }
                break;
            case WM_RBUTTONUP:
            case WM_CONTEXTMENU:
                self->ShowTrayMenu();
                break;
            default:
                break;
            }
        }
        return 0;
    case WM_CLOSE:
        if (self != nullptr) {
            self->RemoveTrayIcon();
            self->UnregisterHotkey();
        }
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

ShellEvents::ShellEvents() : impl_(std::make_unique<Impl>()) {}

ShellEvents::~ShellEvents() {
    impl_->Stop();
}

bool ShellEvents::Start(HotkeySpec hotkey, TrayText text, Callback on_show_launcher, Callback on_open_settings,
                        Callback on_exit) {
    return impl_->Start(hotkey, std::move(text), std::move(on_show_launcher), std::move(on_open_settings),
                        std::move(on_exit));
}

bool ShellEvents::RequestLauncherActivation() {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        if (const HWND window = FindWindowW(kWindowClassName, nullptr)) {
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            if (process != 0) {
                /* Explorer may have granted the newly launched process foreground access. */
                (void)AllowSetForegroundWindow(process);
                if (PostMessageW(window, kActivateLauncherMessage, 0, 0) != FALSE) {
                    return true;
                }
                if (GetLastError() == ERROR_ACCESS_DENIED) {
                    return false;
                }
            }
        }
        std::this_thread::sleep_for(50ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

void ShellEvents::UpdateTrayText(TrayText text) {
    impl_->UpdateTrayText(std::move(text));
}

void ShellEvents::ShowNotification(std::wstring title, std::wstring text) {
    impl_->ShowNotification(std::move(title), std::move(text));
}

bool ShellEvents::UpdateHotkey(HotkeySpec hotkey) {
    return impl_->UpdateHotkey(hotkey);
}

void ShellEvents::Stop() {
    impl_->Stop();
}

} // namespace spot::platform
