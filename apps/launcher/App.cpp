#include "shell_common.h"

#include "App.h"

#include <winrt/Microsoft.UI.Xaml.Controls.h>

#include "app_services.h"
#include "spot/common/log.h"
#include "spot/platform/shell_events.h"
#include "spot/platform/utf.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace winrt::SpotSearching::implementation {
namespace {

std::string ToUtf8(hstring const& text) {
    return spot::platform::ToUtf8(std::wstring_view{text.c_str(), text.size()});
}

/* 日志尚未就绪时（AppServices 失败）把原因落到 %TEMP%，否则启动崩溃完全无声。 */
void WriteStartupError(std::wstring_view text) {
    wchar_t temp[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, temp);
    if (length == 0 || length >= MAX_PATH) {
        return;
    }
    std::wstring path{temp, length};
    path += L"SpotSearching.startup.log";

    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    const std::string utf8 = spot::platform::ToUtf8(text) + "\r\n";
    DWORD written = 0;
    WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    CloseHandle(file);
}

} // namespace

App::App(bool startup) : startup_(startup) {
    /* 运行时 XAML 没有 XAML 编译器生成的元数据提供器，这里显式交给 WinUI 自带的实现。 */
    try {
        XamlTypeInfo::XamlControlsXamlMetaDataProvider::Initialize();
        metadata_provider_ = XamlTypeInfo::XamlControlsXamlMetaDataProvider{};
    } catch (hresult_error const& error) {
        WriteStartupError(L"元数据提供器初始化失败: " + std::wstring{error.message().c_str()});
    }
}

Markup::IXamlType App::GetXamlType(Windows::UI::Xaml::Interop::TypeName const& type) const {
    return metadata_provider_.GetXamlType(type);
}

Markup::IXamlType App::GetXamlType(hstring const& full_name) const {
    return metadata_provider_.GetXamlType(full_name);
}

com_array<Markup::XmlnsDefinition> App::GetXmlnsDefinitions() {
    return metadata_provider_.GetXmlnsDefinitions();
}

void App::ApplyThemeResources() {
    /* 运行时 XAML 不会自动带入控件样式：把 WinUI 的主题字典合并进应用资源。 */
    auto resources = Resources();
    if (!resources) {
        resources = ResourceDictionary{};
        Resources(resources);
    }
    resources.MergedDictionaries().Append(Controls::XamlControlsResources{});
}

void App::StartShellEvents() {
    auto& services = ::SpotSearching::AppServices::Instance();
    auto const& config = services.configuration().config();

    spot::platform::HotkeySpec hotkey = spot::platform::ParseHotkey(spot::platform::FromUtf8(config.hotkey));
    if (!hotkey.valid()) {
        hotkey = spot::platform::ParseHotkey(L"Ctrl+Alt+Space");
    }

    auto const& strings = services.strings();
    spot::platform::TrayText text;
    text.tooltip = strings.Get(L"Tray.Tooltip");
    text.open_settings = strings.Get(L"Tray.OpenSettings");
    text.exit = strings.Get(L"Tray.Exit");

    auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
    auto weak_self = get_weak();

    /* 托盘/热键回调在消息线程触发，统一切回 UI 线程再动窗口。 */
    const auto marshal = [dispatcher, weak_self](void (App::*action)()) {
        return [dispatcher, weak_self, action]() {
            if (!dispatcher) {
                return;
            }
            dispatcher.TryEnqueue([weak_self, action]() {
                if (auto self = weak_self.get()) {
                    (self.get()->*action)();
                }
            });
        };
    };

    services.shell_events().Start(hotkey, std::move(text), marshal(&App::ShowLauncher), marshal(&App::OpenSettings),
                                  marshal(&App::ExitApp));
}

void App::ApplyThemeToWindows() {
    const ::SpotSearching::ThemeChoice choice = ::SpotSearching::AppServices::Instance().theme();
    if (launcher_) {
        launcher_->ApplyTheme(choice);
    }
    if (manager_) {
        manager_->ApplyTheme(choice);
    }
}

void App::ApplyLanguageToWindows() {
    auto& services = ::SpotSearching::AppServices::Instance();
    const auto& strings = services.strings();
    services.shell_events().UpdateTrayText(
        {strings.Get(L"Tray.Tooltip"), strings.Get(L"Tray.OpenSettings"), strings.Get(L"Tray.Exit")});
    if (launcher_) {
        launcher_->ApplyLocalizedText();
    }
    if (manager_) {
        manager_->ApplyLocalizedText();
    }
}

void App::ShowLauncher() {
    if (launcher_) {
        launcher_->Show();
    }
}

void App::OpenSettings() {
    if (launcher_) {
        launcher_->Hide();
    }
    if (!manager_) {
        manager_ = winrt::make_self<::SpotSearching::ManagerWindow>();
        auto weak_self = get_weak();
        manager_->window().Closed([weak_self](IInspectable const&, WindowEventArgs const&) {
            if (auto self = weak_self.get()) {
                self->manager_ = nullptr;
            }
        });
    }
    manager_->Activate();
}

void App::ExitApp() {
    if (exiting_) {
        return;
    }
    exiting_ = true;
    contrast_changed_.revoke();
    animations_changed_.revoke();
    ::SpotSearching::AppServices::Instance().shell_events().Stop();
    if (launcher_) {
        launcher_->Shutdown();
    }
    ::SpotSearching::AppServices::Teardown();
    if (auto app = Application::Current()) {
        app.Exit();
    }
}

winrt::fire_and_forget App::CheckForUpdates() {
    auto lifetime = get_strong();
    auto& services = ::SpotSearching::AppServices::Instance();
    const auto& config = services.configuration().config();
    if (config.update_enabled == 0 || config.update_manifest_url[0] == '\0' || !services.updates()) {
        co_return;
    }

    const std::string url = config.update_manifest_url;
    const std::string channel = config.update_channel;
    auto updates = services.updates();
    const auto alive = services.alive_token();
    const apartment_context ui;
    co_await resume_background();
    auto result = updates->CheckForUpdate(url, channel);
    co_await ui;
    if (exiting_ || !alive->load(std::memory_order_acquire)) {
        co_return;
    }
    if (result.status != SPOT_OK) {
        SPOT_LOG_WARN("自动检查更新失败：%s", result.error.c_str());
        co_return;
    }
    if (!result.available) {
        co_return;
    }

    services.SetAvailableUpdate(result.release);
    SPOT_LOG_INFO("发现新版本 %s（通道 %s）", result.release.version.c_str(), result.release.channel.c_str());
    const auto& strings = services.strings();
    const std::wstring version = spot::platform::FromUtf8(result.release.version);
    services.shell_events().ShowNotification(strings.Get(L"Update.Notification.Title"),
                                             strings.Format(L"Update.Notification.Text", {version}));
}

void App::OnLaunched(LaunchActivatedEventArgs const&) {
    try {
        ApplyThemeResources();

        /* 启动顺序：路径 → 日志 → 配置 → 服务 → 窗口 → 托盘/快捷键。 */
        auto& services = ::SpotSearching::AppServices::Instance();

        /* 主题切换由设置页发起，外壳负责刷新所有窗口。 */
        auto weak_self = get_weak();
        services.SetThemeChangedHandler([weak_self]() {
            if (auto self = weak_self.get()) {
                self->ApplyThemeToWindows();
            }
        });

        services.SetLanguageChangedHandler([weak_self] {
            if (auto self = weak_self.get()) {
                self->ApplyLanguageToWindows();
            }
        });

        services.SetExitHandler([weak_self] {
            if (auto self = weak_self.get()) {
                self->ExitApp();
            }
        });

        launcher_ = winrt::make_self<::SpotSearching::LauncherWindow>();
        StartShellEvents();
        CheckForUpdates();
        try {
            using namespace Windows::UI::ViewManagement;
            const auto queue = launcher_->window().DispatcherQueue();
            const auto refresh = [queue, weak_self](auto&&, auto&&) {
                queue.TryEnqueue([weak_self] {
                    if (auto self = weak_self.get(); self && self->contrast_changed_) {
                        self->ApplyThemeToWindows();
                    }
                });
            };
            accessibility_ = AccessibilitySettings{};
            contrast_changed_ = accessibility_.HighContrastChanged(auto_revoke, refresh);
            ui_settings_ = UISettings{};
            if (const auto modern_ui = ui_settings_.try_as<IUISettings6>()) {
                animations_changed_ = modern_ui.AnimationsEnabledChanged(auto_revoke, refresh);
            }
        } catch (const hresult_error& error) {
            SPOT_LOG_WARN("appearance notifications unavailable (0x%08X)", static_cast<unsigned>(error.code().value));
        }
    } catch (hresult_error const& error) {
        const std::string message = ToUtf8(error.message());
        SPOT_LOG_CRITICAL("界面载入失败（0x%08X）：%s", static_cast<unsigned>(error.code().value), message.c_str());
        WriteStartupError(L"界面载入失败: " + std::wstring{error.message().c_str()});
        Exit();
        return;
    } catch (std::exception const& error) {
        WriteStartupError(L"启动失败: " + spot::platform::FromUtf8(error.what()));
        Exit();
        return;
    }

    if (startup_) {
        return;
    }
    /* 首次启动直接打开设置：快捷键与托盘就绪后，Launcher 交给用户按快捷键唤起。 */
    try {
        OpenSettings();
    } catch (hresult_error const& error) {
        const std::string message = ToUtf8(error.message());
        SPOT_LOG_ERROR("设置窗口载入失败（0x%08X）：%s", static_cast<unsigned>(error.code().value), message.c_str());
        WriteStartupError(L"设置窗口载入失败: " + std::wstring{error.message().c_str()});
    } catch (std::exception const& error) {
        WriteStartupError(L"设置窗口载入失败: " + spot::platform::FromUtf8(error.what()));
    }
}

} // namespace winrt::SpotSearching::implementation
