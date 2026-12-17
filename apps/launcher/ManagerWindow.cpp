#include "shell_common.h"

#include "ManagerWindow.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <shobjidl.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.Storage.Pickers.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.ViewManagement.h>

#include "app_services.h"
#include "spot/common/log.h"
#include "spot/common/version.h"
#include "spot/platform/diagnostics.h"
#include "spot/platform/file_catalog.h"
#include "spot/platform/shell_events.h"
#include "spot/platform/shell.h"
#include "spot/platform/utf.h"
#include "spot/services/llm_provider_catalog.h"
#include "window_utils.h"
#include "xaml_loader.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
using namespace Microsoft::UI::Xaml::Media::Animation;

namespace SpotSearching {
namespace {

/* XAML 的 Duration 不是 TimeSpan：必须经 DurationHelper 构造。 */
Duration Milliseconds(int value) {
    return DurationHelper::FromTimeSpan(winrt::Windows::Foundation::TimeSpan{std::chrono::milliseconds{value}});
}

std::wstring TagOf(NavigationViewItem const& item) {
    const hstring tag = unbox_value_or<hstring>(item.Tag(), L"");
    return std::wstring{tag.c_str(), tag.size()};
}

std::wstring TextOf(hstring const& text) {
    return std::wstring{text.c_str(), text.size()};
}

} // namespace

ManagerWindow::ManagerWindow() {
    root_ = LoadXamlLayout(L"ManagerWindow.xaml");

    window_ = Window{};
    window_.Title(L"SpotSearching");
    window_.Content(root_);

    title_bar_drag_area_ = FindNamed<FrameworkElement>(root_, L"TitleBarDragArea");
    app_title_ = FindNamed<TextBlock>(root_, L"AppTitle");
    nav_ = FindNamed<NavigationView>(root_, L"Nav");
    page_host_ = FindNamed<StackPanel>(root_, L"PageHost");
    page_title_ = FindNamed<TextBlock>(root_, L"PageTitle");
    page_description_ = FindNamed<TextBlock>(root_, L"PageDescription");
    feature_card_ = FindNamed<Border>(root_, L"FeatureCard");
    feature_panel_ = FindNamed<StackPanel>(root_, L"FeaturePanel");

    general_panel_ = FindNamed<StackPanel>(root_, L"GeneralPanel");
    startup_ = FindNamed<CheckBox>(root_, L"StartAtSignIn");
    save_startup_ = FindNamed<Button>(root_, L"SaveStartup");
    startup_feedback_ = FindNamed<TextBlock>(root_, L"StartupFeedback");
    save_startup_.Click([this](auto&&, auto&&) { UpdateStartup(unbox_value_or<bool>(startup_.IsChecked(), false)); });
    hotkey_label_ = FindNamed<TextBlock>(root_, L"HotkeyLabel");
    hotkey_box_ = FindNamed<TextBox>(root_, L"HotkeyBox");
    hotkey_save_button_ = FindNamed<Button>(root_, L"HotkeySaveButton");
    hotkey_hint_ = FindNamed<TextBlock>(root_, L"HotkeyHint");
    hotkey_status_ = FindNamed<TextBlock>(root_, L"HotkeyStatus");
    theme_label_ = FindNamed<TextBlock>(root_, L"ThemeLabel");
    theme_hint_ = FindNamed<TextBlock>(root_, L"ThemeHint");
    theme_box_ = FindNamed<ComboBox>(root_, L"ThemeBox");
    theme_system_item_ = FindNamed<ComboBoxItem>(root_, L"ThemeSystemItem");
    theme_light_item_ = FindNamed<ComboBoxItem>(root_, L"ThemeLightItem");
    theme_dark_item_ = FindNamed<ComboBoxItem>(root_, L"ThemeDarkItem");

    ApplyChrome();

    nav_.SelectionChanged({this, &ManagerWindow::OnNavigationSelectionChanged});
    hotkey_save_button_.Click({this, &ManagerWindow::OnSaveHotkey});
    theme_box_.SelectionChanged({this, &ManagerWindow::OnThemeSelectionChanged});

    BindSearchSettings();
    ApplyLocalizedText();
    ApplyTheme(::SpotSearching::AppServices::Instance().theme());

    if (nav_.MenuItems().Size() > 0) {
        nav_.SelectedItem(nav_.MenuItems().GetAt(0));
    }
}

void ManagerWindow::ApplyChrome() {
    auto app_window = window_.AppWindow();

    /* 尺寸按 DIP 描述；AppWindow 用物理像素，高 DPI 下不换算会裁掉右侧内容。 */
    const HWND handle = WindowHandleOf(window_);
    app_window.Resize({ScaleForDpi(handle, 980), ScaleForDpi(handle, 700)});

    ApplyRoundedCorners(handle);
    has_backdrop_ = TryApplyBackdrop(window_, /*acrylic=*/false);

    /* 自定义标题栏：Mica 一直铺到窗口顶部，标题文字压在拖动区里。 */
    try {
        window_.ExtendsContentIntoTitleBar(true);
        window_.SetTitleBar(title_bar_drag_area_);
    } catch (hresult_error const&) {
        /* 自定义标题栏失败不影响功能：退回到系统标题栏。 */
    }
}

void ManagerWindow::ApplyTheme(ThemeChoice choice) {
    ApplyThemeToElement(root_, choice);

    const bool contrast = HighContrastEnabled();
    if (auto panel = root_.try_as<Panel>()) {
        panel.Background(SolidColorBrush{contrast        ? SystemColor(COLOR_WINDOW)
                                         : has_backdrop_ ? winrt::Windows::UI::Color{}
                                                         : FallbackSurfaceColor(choice)});
    }
    if (!MotionEnabled() && page_storyboard_) {
        page_storyboard_.Stop();
    }

    SyncThemeSelection();
}

void ManagerWindow::SyncThemeSelection() {
    if (!theme_box_) {
        return;
    }
    const ThemeChoice current = ::SpotSearching::AppServices::Instance().theme();
    const int index = current == ThemeChoice::Light ? 1 : (current == ThemeChoice::Dark ? 2 : 0);

    suppress_theme_event_ = true;
    theme_box_.SelectedIndex(index);
    suppress_theme_event_ = false;
}

void ManagerWindow::Activate() {
    window_.Activate();
    ForceForeground(WindowHandleOf(window_));
}

void ManagerWindow::ApplyLocalizedNavigation() {
    auto const& strings = ::SpotSearching::AppServices::Instance().strings();

    app_title_.Text(hstring{strings.Get(L"App.DisplayName")});

    for (auto const& entry : nav_.MenuItems()) {
        auto item = entry.try_as<NavigationViewItem>();
        if (!item) {
            continue;
        }
        const std::wstring key = L"Nav." + TagOf(item);
        item.Content(box_value(strings.Get(key)));
    }

    hotkey_label_.Text(hstring{strings.Get(L"Manager.general.Hotkey.Label")});
    hotkey_save_button_.Content(box_value(strings.Get(L"Manager.general.Hotkey.Save")));
    hotkey_hint_.Text(hstring{strings.Get(L"Manager.general.Hotkey.Hint")});
    theme_label_.Text(hstring{strings.Get(L"Manager.general.Theme.Label")});
    theme_hint_.Text(hstring{strings.Get(L"Manager.general.Theme.Hint")});
    theme_system_item_.Content(box_value(strings.Get(L"Manager.general.Theme.System")));
    theme_light_item_.Content(box_value(strings.Get(L"Manager.general.Theme.Light")));
    theme_dark_item_.Content(box_value(strings.Get(L"Manager.general.Theme.Dark")));
}

void ManagerWindow::ApplyLocalizedText() {
    ApplyLocalizedNavigation();
    LocalizeSearchSettings();
    const auto& strings = AppServices::Instance().strings();
    startup_.Content(box_value(strings.Get(L"Settings.Startup.Enable")));
    save_startup_.Content(box_value(strings.Get(L"Settings.Startup.Save")));
    Automation::AutomationProperties::SetLiveSetting(startup_feedback_,
                                                     Automation::Peers::AutomationLiveSetting::Polite);
    if (!active_page_.empty()) {
        hotkey_status_.Text(L"");
        index_feedback_.Text(L"");
        search_feedback_.Text(L"");
        ShowPage(std::wstring{active_page_});
    }
}

void ManagerWindow::LocalizeSearchSettings() {
    const auto& strings = AppServices::Instance().strings();
    const auto label = [&](const wchar_t* name, const wchar_t* key) {
        auto text = FindNamed<TextBlock>(root_, name);
        text.Text(hstring{strings.Get(key)});
        return text;
    };
    index_rebuild_.Content(box_value(strings.Get(L"Settings.Index.Rebuild")));
    add_location_.Content(box_value(strings.Get(L"Settings.Index.Add")));
    remove_location_.Content(box_value(strings.Get(L"Settings.Index.Remove")));
    save_result_limit_.Content(box_value(strings.Get(L"Manager.general.Hotkey.Save")));
    label(L"DefaultLocationsLabel", L"Settings.Index.Default");
    const auto custom_label = label(L"CustomLocationsLabel", L"Settings.Index.Custom");
    search_apps_.Content(box_value(strings.Get(L"Settings.Search.Applications")));
    search_files_.Content(box_value(strings.Get(L"Settings.Search.Files")));
    search_windows_search_.Content(box_value(strings.Get(L"Settings.Search.WindowsSearch")));
    result_order_.Header(box_value(strings.Get(L"Settings.Search.Order")));
    FindNamed<ComboBoxItem>(root_, L"RelevanceOrder").Content(box_value(strings.Get(L"Settings.Search.Relevance")));
    FindNamed<ComboBoxItem>(root_, L"NameOrder").Content(box_value(strings.Get(L"Settings.Search.Name")));
    Automation::AutomationProperties::SetLiveSetting(search_feedback_,
                                                     Automation::Peers::AutomationLiveSetting::Polite);
    const auto limit_label = label(L"ResultLimitLabel", L"Settings.Search.Limit");
    const auto limit_hint = label(L"ResultLimitHint", L"Settings.Search.LimitHint");
    Automation::AutomationProperties::SetLabeledBy(custom_locations_, custom_label);
    Automation::AutomationProperties::SetLabeledBy(result_limit_, limit_label);
    Automation::AutomationProperties::SetHelpText(result_limit_, limit_hint.Text());
    Automation::AutomationProperties::SetLabeledBy(hotkey_box_, hotkey_label_);
    Automation::AutomationProperties::SetHelpText(hotkey_box_, hotkey_hint_.Text());
    Automation::AutomationProperties::SetLabeledBy(theme_box_, theme_label_);
}

void ManagerWindow::ShowPage(std::wstring const& tag) {
    active_page_ = tag;
    auto const& strings = ::SpotSearching::AppServices::Instance().strings();

    const std::wstring title_key = L"Manager." + tag + L".Title";
    const std::wstring description_key = L"Manager." + tag + L".Description";

    page_title_.Text(hstring{strings.Get(title_key)});
    page_description_.Text(hstring{strings.Get(description_key)});

    const bool is_general = tag == L"general";
    const bool is_index = tag == L"indexing";
    const bool is_search = tag == L"search";
    general_panel_.Visibility(is_general ? Visibility::Visible : Visibility::Collapsed);
    index_panel_.Visibility(is_index ? Visibility::Visible : Visibility::Collapsed);
    search_panel_.Visibility(is_search ? Visibility::Visible : Visibility::Collapsed);
    const bool feature_page = !is_general && !is_index && !is_search;
    feature_card_.Visibility(feature_page ? Visibility::Visible : Visibility::Collapsed);
    RenderFeaturePage();
    index_timer_.Stop();
    if (is_general) {
        LoadGeneralPage();
        UpdateStartup(std::nullopt);
    } else if (is_index) {
        LoadIndexDirectories();
        RefreshIndexStatus();
        index_timer_.Start();
    } else if (is_search && !saving_) {
        const auto& config = AppServices::Instance().configuration().config();
        result_limit_.Text(hstring{std::to_wstring(config.max_results)});
        search_apps_.IsChecked(config.search_apps != 0);
        search_files_.IsChecked(config.search_files != 0);
        search_windows_search_.IsChecked(config.enable_windows_search != 0);
        result_order_.SelectedIndex(config.sort_by_name ? 1 : 0);
    }
    PlayPageAnimation();
}

void ManagerWindow::LoadGeneralPage() {
    auto const& config = ::SpotSearching::AppServices::Instance().configuration().config();
    std::wstring hotkey = spot::platform::FromUtf8(config.hotkey);

    /* 统一显示为规范写法；配置里出现无法识别的值时原样展示，交给用户改。 */
    const spot::platform::HotkeySpec spec = spot::platform::ParseHotkey(hotkey);
    if (spec.valid()) {
        hotkey = spot::platform::FormatHotkey(spec);
    }

    hotkey_box_.Text(hstring{hotkey});
    hotkey_status_.Text(L"");
    SyncThemeSelection();
}

winrt::fire_and_forget ManagerWindow::UpdateStartup(std::optional<bool> enabled) {
    if (startup_busy_) {
        co_return;
    }
    auto lifetime = get_strong();
    startup_busy_ = true;
    UpdateSettingsControls();
    startup_feedback_.Text(L"");
    const apartment_context ui;
    co_await resume_background();
    const spot_status write = enabled ? spot::platform::SetStartupRegistration(*enabled) : SPOT_OK;
    bool registered = false;
    const auto read = spot::platform::ReadStartupRegistration(registered);
    co_await ui;
    startup_busy_ = false;
    if (closed_) {
        co_return;
    }
    startup_known_ = read == SPOT_OK;
    if (startup_known_) {
        startup_.IsChecked(registered);
    }
    UpdateSettingsControls();
    if (write != SPOT_OK || read != SPOT_OK || enabled) {
        const auto& strings = AppServices::Instance().strings();
        const auto status = write != SPOT_OK ? write : read;
        startup_feedback_.Text(
            hstring{strings.Get(status == SPOT_OK ? L"Settings.Saved" : spot::ui::StatusResourceKey(status))});
    }
}

void ManagerWindow::PlayPageAnimation() {
    if (!MotionEnabled()) {
        if (page_storyboard_) {
            page_storyboard_.Stop();
        }
        return;
    }
    if (!page_storyboard_) {
        auto offset = TranslateTransform{};
        if (page_host_) {
            page_host_.RenderTransform(offset);
        }

        CubicEase ease;
        ease.EasingMode(EasingMode::EaseOut);

        DoubleAnimation fade;
        fade.From(0.0);
        fade.To(1.0);
        fade.Duration(Milliseconds(180));
        Storyboard::SetTarget(fade, page_host_);
        Storyboard::SetTargetProperty(fade, L"Opacity");

        DoubleAnimation rise;
        rise.From(10.0);
        rise.To(0.0);
        rise.Duration(Milliseconds(200));
        rise.EasingFunction(ease);
        Storyboard::SetTarget(rise, offset);
        Storyboard::SetTargetProperty(rise, L"Y");

        page_storyboard_ = Storyboard{};
        page_storyboard_.Children().Append(fade);
        page_storyboard_.Children().Append(rise);
    }

    page_storyboard_.Stop();
    page_storyboard_.Begin();
}

void ManagerWindow::OnSaveHotkey(IInspectable const&, RoutedEventArgs const&) {
    auto& services = ::SpotSearching::AppServices::Instance();
    const std::wstring text = TextOf(hotkey_box_.Text());
    const bool applied = services.ApplyHotkey(text);

    auto const& strings = services.strings();
    const std::wstring message =
        strings.Get(applied ? L"Manager.general.Hotkey.Saved" : L"Manager.general.Hotkey.Invalid");
    hotkey_status_.Text(hstring{message});

    if (applied) {
        LoadGeneralPage();
        hotkey_status_.Text(hstring{message});
    }
}

void ManagerWindow::OnThemeSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (suppress_theme_event_ || !theme_box_) {
        return;
    }

    const int index = theme_box_.SelectedIndex();
    const ThemeChoice choice = index == 1 ? ThemeChoice::Light : (index == 2 ? ThemeChoice::Dark : ThemeChoice::System);
    if (choice != AppServices::Instance().theme()) {
        InterfaceSettings changes;
        changes.theme = choice;
        SaveInterface(changes);
    }
}

void ManagerWindow::BindSearchSettings() {
    auto& services = AppServices::Instance();
    index_panel_ = FindNamed<StackPanel>(root_, L"IndexPanel");
    search_panel_ = FindNamed<StackPanel>(root_, L"SearchPanel");
    index_state_ = FindNamed<TextBlock>(root_, L"IndexState");
    index_count_ = FindNamed<TextBlock>(root_, L"IndexCount");
    custom_locations_ = FindNamed<ListView>(root_, L"CustomLocations");
    index_feedback_ = FindNamed<TextBlock>(root_, L"IndexFeedback");
    search_feedback_ = FindNamed<TextBlock>(root_, L"SearchFeedback");
    result_limit_ = FindNamed<TextBox>(root_, L"ResultLimit");
    search_apps_ = FindNamed<CheckBox>(root_, L"SearchApplications");
    search_files_ = FindNamed<CheckBox>(root_, L"SearchFiles");
    search_windows_search_ = FindNamed<CheckBox>(root_, L"SearchWindowsSearch");
    result_order_ = FindNamed<ComboBox>(root_, L"ResultOrder");
    index_pause_ = FindNamed<Button>(root_, L"IndexPause");
    index_rebuild_ = FindNamed<Button>(root_, L"IndexRebuild");
    add_location_ = FindNamed<Button>(root_, L"AddLocation");
    remove_location_ = FindNamed<Button>(root_, L"RemoveLocation");
    save_result_limit_ = FindNamed<Button>(root_, L"SaveResultLimit");

    std::wstring defaults;
    for (const auto& path : services.default_index_directories()) {
        if (!defaults.empty()) {
            defaults += L'\n';
        }
        defaults += path.native();
    }
    FindNamed<TextBlock>(root_, L"DefaultLocations").Text(hstring{defaults});

    const auto weak = get_weak();
    add_location_.Click([weak](auto&&, auto&&) {
        if (auto self = weak.get()) {
            self->PickDirectory();
        }
    });
    remove_location_.Click([this](auto&&, auto&&) { RemoveDirectory(); });
    save_result_limit_.Click([this](auto&&, auto&&) { SaveResultLimit(); });
    result_limit_.KeyDown([this](auto&&, Input::KeyRoutedEventArgs const& args) {
        if (args.Key() == Windows::System::VirtualKey::Enter && save_result_limit_.IsEnabled()) {
            args.Handled(true);
            SaveResultLimit();
        }
    });
    custom_locations_.SelectionChanged([this](auto&&, auto&&) { UpdateSettingsControls(); });
    index_pause_.Click([this](auto&&, auto&&) {
        if (const auto files = AppServices::Instance().files()) {
            if (files->State() == "paused") {
                files->Resume();
            } else {
                files->Pause();
            }
            RefreshIndexStatus();
        }
    });
    index_rebuild_.Click([this](auto&&, auto&&) {
        if (const auto files = AppServices::Instance().files()) {
            files->Rebuild();
            index_feedback_.Text(L"");
            RefreshIndexStatus();
        }
    });
    index_timer_ = DispatcherTimer{};
    index_timer_.Interval(std::chrono::milliseconds{500});
    index_timer_.Tick([weak](auto&&, auto&&) {
        if (auto self = weak.get()) {
            self->RefreshIndexStatus();
        }
    });
    window_.Closed([weak](auto&&, auto&&) {
        if (auto self = weak.get()) {
            self->closed_ = true;
            self->index_timer_.Stop();
        }
    });
}

void ManagerWindow::LoadIndexDirectories() {
    const auto& config = AppServices::Instance().configuration().config();
    custom_directories_.clear();
    custom_locations_.Items().Clear();
    for (std::size_t i = 0; i < config.index_dir_count; ++i) {
        custom_directories_.emplace_back(config.index_dirs[i]);
        TextBlock entry;
        entry.Text(hstring{spot::platform::FromUtf8(custom_directories_.back())});
        entry.TextWrapping(TextWrapping::Wrap);
        custom_locations_.Items().Append(entry);
    }
    UpdateSettingsControls();
}

void ManagerWindow::RefreshIndexStatus() {
    auto& services = AppServices::Instance();
    const auto* files = services.files();
    const auto state = files ? files->State() : "disabled";
    const auto& strings = services.strings();
    const hstring status{strings.Get(L"Settings.Index.State." + spot::platform::FromUtf8(state))};
    if (index_state_.Text() != status) {
        index_state_.Text(status);
    }
    const auto snapshot = files ? files->Snapshot() : nullptr;
    const hstring count{strings.Format(L"Settings.Index.Count", {std::to_wstring(snapshot ? snapshot->size() : 0)})};
    if (index_count_.Text() != count) {
        index_count_.Text(count);
    }
    const auto pause_text = strings.Get(state == "paused" ? L"Settings.Index.Resume" : L"Settings.Index.Pause");
    if (unbox_value_or<hstring>(index_pause_.Content(), L"") != pause_text) {
        index_pause_.Content(box_value(pause_text));
    }
    UpdateSettingsControls();
}

void ManagerWindow::UpdateSettingsControls() {
    const auto files = AppServices::Instance().files();
    const auto state = files ? files->State() : "disabled";
    const bool idle = !saving_ && !picking_;
    add_location_.IsEnabled(idle);
    remove_location_.IsEnabled(idle && custom_locations_.SelectedIndex() >= 0);
    index_pause_.IsEnabled(files && idle);
    index_rebuild_.IsEnabled(files && idle && state != "paused" && state != "scanning");
    result_limit_.IsEnabled(idle);
    search_apps_.IsEnabled(idle);
    search_files_.IsEnabled(idle);
    search_windows_search_.IsEnabled(idle);
    result_order_.IsEnabled(idle);
    startup_.IsEnabled(startup_known_ && !startup_busy_);
    save_startup_.IsEnabled(startup_known_ && !startup_busy_);
    save_result_limit_.IsEnabled(idle);
    hotkey_save_button_.IsEnabled(idle);
    theme_box_.IsEnabled(idle);
    if (feature_save_) {
        feature_save_.IsEnabled(idle && !update_busy_);
    }
    if (feature_choice_) {
        feature_choice_.IsEnabled(idle && !update_busy_);
    }
}

winrt::fire_and_forget ManagerWindow::PickDirectory() {
    auto lifetime = get_strong();
    picking_ = true;
    index_feedback_.Text(L"");
    UpdateSettingsControls();
    std::wstring picked;
    try {
        Windows::Storage::Pickers::FolderPicker picker;
        winrt::check_hresult(picker.as<IInitializeWithWindow>()->Initialize(WindowHandleOf(window_)));
        picker.FileTypeFilter().Append(L"*");
        if (const auto folder = co_await picker.PickSingleFolderAsync()) {
            picked = TextOf(folder.Path());
        }
    } catch (const hresult_error&) {
        if (!closed_) {
            index_feedback_.Text(hstring{AppServices::Instance().strings().Get(L"Settings.Index.PickerFailed")});
        }
    }
    if (closed_) {
        co_return;
    }
    picking_ = false;
    UpdateSettingsControls();
    if (picked.empty()) {
        co_return;
    }
    LoadIndexDirectories();
    auto& services = AppServices::Instance();
    const auto normalized = spot::platform::NormalizeFilePath(picked);
    auto configured = services.default_index_directories();
    for (const auto& directory : custom_directories_) {
        configured.emplace_back(spot::platform::FromUtf8(directory));
    }
    const auto existing = spot::platform::NormalizeIndexDirectories(configured);
    configured.push_back(normalized);
    if (normalized.empty() || spot::platform::NormalizeIndexDirectories(std::move(configured)) == existing) {
        index_feedback_.Text(hstring{services.strings().Get(L"Settings.Index.AlreadyCovered")});
        co_return;
    }
    auto directories = custom_directories_;
    directories.push_back(spot::platform::ToUtf8(picked));
    SaveSettings(services.configuration().config().max_results, std::move(directories));
}

winrt::fire_and_forget ManagerWindow::PickContentDirectory() {
    if (saving_ || picking_) {
        co_return;
    }
    auto lifetime = get_strong();
    picking_ = true;
    UpdateSettingsControls();
    std::wstring picked;
    try {
        Windows::Storage::Pickers::FolderPicker picker;
        winrt::check_hresult(picker.as<IInitializeWithWindow>()->Initialize(WindowHandleOf(window_)));
        picker.FileTypeFilter().Append(L"*");
        if (const auto folder = co_await picker.PickSingleFolderAsync()) {
            picked = TextOf(folder.Path());
        }
    } catch (const hresult_error&) {
        if (!closed_ && feature_feedback_) {
            feature_feedback_.Text(hstring{AppServices::Instance().strings().Get(L"Settings.Index.PickerFailed")});
        }
    }
    if (closed_) {
        co_return;
    }
    picking_ = false;
    UpdateSettingsControls();
    if (picked.empty()) {
        co_return;
    }
    auto& services = AppServices::Instance();
    const auto& config = services.configuration().config();
    std::vector<std::string> directories;
    for (std::size_t i = 0; i < config.ai_content_dir_count; ++i) {
        directories.emplace_back(config.ai_content_dirs[i]);
    }
    const auto normalized = spot::platform::NormalizeFilePath(picked);
    if (normalized.empty()) {
        co_return;
    }
    for (const std::string& existing : directories) {
        if (spot::platform::NormalizeFilePath(spot::platform::FromUtf8(existing)).native() == normalized.native()) {
            if (feature_feedback_) {
                feature_feedback_.Text(hstring{services.strings().Get(L"Settings.Index.AlreadyCovered")});
            }
            co_return;
        }
    }
    directories.push_back(spot::platform::ToUtf8(picked));
    AiSettings changes;
    changes.content_dirs = std::move(directories);
    SaveAi(std::move(changes));
}

void ManagerWindow::RemoveDirectory() {
    const int index = custom_locations_.SelectedIndex();
    if (index < 0 || static_cast<std::size_t>(index) >= custom_directories_.size()) {
        return;
    }
    auto directories = custom_directories_;
    directories.erase(directories.begin() + index);
    SaveSettings(AppServices::Instance().configuration().config().max_results, std::move(directories));
}

void ManagerWindow::SaveResultLimit() {
    const auto input = spot::platform::ToUtf8(TextOf(result_limit_.Text()));
    int limit = 0;
    const auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), limit);
    if (error != std::errc{} || end != input.data() + input.size() || limit < 1 || limit > 200) {
        search_feedback_.Text(hstring{AppServices::Instance().strings().Get(L"Settings.Search.InvalidLimit")});
        return;
    }
    SaveSettings(limit, std::nullopt);
}

winrt::fire_and_forget ManagerWindow::SaveSettings(int max_results,
                                                   std::optional<std::vector<std::string>> directories) {
    auto lifetime = get_strong();
    auto& feedback = directories ? index_feedback_ : search_feedback_;
    auto& services = AppServices::Instance();
    const bool update_index = directories.has_value();
    saving_ = true;
    feedback.Text(hstring{services.strings().Get(L"Settings.Saving")});
    UpdateSettingsControls();
    spot_status status = SPOT_ERR_INTERNAL;
    std::optional<spot::services::SearchPreferences> search;
    std::optional<bool> windows_search;
    if (!update_index) {
        search = spot::services::SearchPreferences{unbox_value_or<bool>(search_apps_.IsChecked(), false),
                                                   unbox_value_or<bool>(search_files_.IsChecked(), false),
                                                   result_order_.SelectedIndex() == 1};
        windows_search = unbox_value_or<bool>(search_windows_search_.IsChecked(), false);
    }
    try {
        status = static_cast<spot_status>(
            co_await services.SaveSearchSettings(max_results, std::move(directories), search, windows_search));
    } catch (const hresult_error&) {
    }
    saving_ = false;
    if (closed_) {
        co_return;
    }
    feedback.Text(hstring{AppServices::Instance().strings().Get(
        status == SPOT_OK ? L"Settings.Saved" : spot::ui::StatusResourceKey(status))});
    if (status == SPOT_OK && update_index) {
        LoadIndexDirectories();
        RefreshIndexStatus();
    } else if (status == SPOT_OK) {
        result_limit_.Text(hstring{std::to_wstring(max_results)});
    }
    UpdateSettingsControls();
}

winrt::fire_and_forget ManagerWindow::SaveAi(AiSettings changes) {
    auto lifetime = get_strong();
    auto& services = AppServices::Instance();
    saving_ = true;
    if (feature_feedback_) {
        feature_feedback_.Text(hstring{services.strings().Get(L"Settings.Saving")});
    }
    spot_status status = SPOT_ERR_INTERNAL;
    try {
        status = static_cast<spot_status>(co_await services.SaveAiSettings(std::move(changes)));
    } catch (const hresult_error&) {
    }
    saving_ = false;
    if (closed_) {
        co_return;
    }
    if (status == SPOT_OK && (active_page_ == L"ai" || active_page_ == L"plugins")) {
        RenderFeaturePage();
    }
    if (feature_feedback_) {
        feature_feedback_.Text(hstring{AppServices::Instance().strings().Get(
            status == SPOT_OK ? L"Settings.Saved" : spot::ui::StatusResourceKey(status))});
    }
}

void ManagerWindow::RenderFeaturePage() {
    feature_panel_.Children().Clear();
    feature_feedback_ = nullptr;
    feature_choice_ = nullptr;
    feature_save_ = nullptr;
    update_feedback_ = nullptr;
    if (feature_card_.Visibility() != Visibility::Visible) {
        return;
    }
    auto& services = AppServices::Instance();
    const auto& strings = services.strings();
    const auto children = feature_panel_.Children();
    const auto text = [&](std::wstring value) {
        TextBlock block;
        block.Text(hstring{value});
        block.TextWrapping(TextWrapping::Wrap);
        children.Append(block);
        return block;
    };
    const auto button = [&](const wchar_t* key, auto handler) {
        Button control;
        control.Content(box_value(strings.Get(key)));
        control.Click(std::move(handler));
        children.Append(control);
        return control;
    };
    const auto weak = get_weak();
    const auto open_path = [weak](std::filesystem::path path) {
        return [weak, path = std::move(path)](auto&&, auto&&) {
            if (const auto self = weak.get(); self && !spot::platform::OpenWithShell(path)) {
                self->feature_feedback_.Text(
                    hstring{AppServices::Instance().strings().Get(L"Settings.Feature.OpenFailed")});
            }
        };
    };
    if (active_page_ == L"language" || active_page_ == L"appearance") {
        const bool language_page = active_page_ == L"language";
        const auto label =
            text(strings.Get(language_page ? L"Settings.Language.Label" : L"Manager.general.Theme.Label"));
        label.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        ComboBox choice;
        Automation::AutomationProperties::SetLabeledBy(choice, label);
        for (const auto* key :
             language_page
                 ? std::array{L"Settings.Language.System", L"Settings.Language.English", L"Settings.Language.Chinese"}
                 : std::array{L"Manager.general.Theme.System", L"Manager.general.Theme.Light",
                              L"Manager.general.Theme.Dark"}) {
            choice.Items().Append(box_value(strings.Get(key)));
        }
        const int selected =
            language_page
                ? static_cast<int>(services.language())
                : (services.theme() == ThemeChoice::Light ? 1 : (services.theme() == ThemeChoice::Dark ? 2 : 0));
        choice.SelectedIndex(selected);
        children.Append(choice);
        feature_choice_ = choice;
        CheckBox reduce_motion{nullptr};
        if (!language_page) {
            reduce_motion = CheckBox{};
            reduce_motion.Content(box_value(strings.Get(L"Settings.Appearance.ReduceMotion")));
            reduce_motion.IsChecked(services.configuration().config().reduce_motion != 0);
            children.Append(reduce_motion);
        }
        feature_save_ = button(L"Manager.general.Hotkey.Save", [weak, language_page, reduce_motion](auto&&, auto&&) {
            if (const auto self = weak.get(); self && !self->saving_ && !self->picking_) {
                const int index = self->feature_choice_.SelectedIndex();
                if (index < 0 || index > 2) {
                    return;
                }
                InterfaceSettings changes;
                if (language_page) {
                    changes.language = static_cast<LanguageChoice>(index);
                } else {
                    changes.theme =
                        index == 1 ? ThemeChoice::Light : (index == 2 ? ThemeChoice::Dark : ThemeChoice::System);
                    changes.reduce_motion = unbox_value_or<bool>(reduce_motion.IsChecked(), false);
                }
                self->SaveInterface(changes);
            }
        });
        if (!language_page) {
            button(L"Settings.Appearance.Accessibility", open_path(L"ms-settings:easeofaccess-display"));
        }
    } else if (active_page_ == L"ai") {
        const auto& config = services.configuration().config();

        text(strings.Get(L"Settings.AI.Semantic.Title")).FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        text(strings.Get(L"Settings.AI.Semantic.Hint"));
        CheckBox semantic;
        semantic.Content(box_value(strings.Get(L"Settings.AI.Semantic.Enable")));
        semantic.IsChecked(config.ai_semantic_enabled != 0);
        children.Append(semantic);
        CheckBox consent;
        consent.Content(box_value(strings.Get(L"Settings.AI.Semantic.Consent")));
        consent.IsChecked(config.ai_upload_consent != 0);
        children.Append(consent);
        CheckBox include_apps;
        include_apps.Content(box_value(strings.Get(L"Settings.AI.Semantic.IncludeApps")));
        include_apps.IsChecked(config.ai_context_apps != 0);
        children.Append(include_apps);

        const auto weak_ai = weak;
        button(L"Settings.AI.Semantic.Save", [weak_ai, semantic, consent, include_apps](auto&&, auto&&) {
            const auto self = weak_ai.get();
            if (!self || self->saving_) {
                return;
            }
            AiSettings changes;
            changes.semantic_enabled = unbox_value_or<bool>(semantic.IsChecked(), false);
            changes.upload_consent = unbox_value_or<bool>(consent.IsChecked(), false);
            changes.include_apps = unbox_value_or<bool>(include_apps.IsChecked(), false);
            self->SaveAi(changes);
        });

        text(strings.Get(L"Settings.AI.Provider.Title")).FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        ComboBox configured;
        std::vector<std::string> ids;
        std::vector<spot_llm_provider> entries;
        for (std::size_t i = 0; i < config.ai_provider_count; ++i) {
            const auto& provider = config.ai_providers[i];
            ids.emplace_back(provider.id);
            entries.push_back(provider);
            configured.Items().Append(
                box_value(hstring{spot::platform::FromUtf8(provider.name[0] != '\0' ? provider.name : provider.id)}));
        }
        if (!ids.empty()) {
            const auto active = std::find(ids.begin(), ids.end(), std::string(config.ai_active_provider));
            configured.SelectedIndex(active == ids.end() ? 0 : static_cast<int>(std::distance(ids.begin(), active)));
        }
        Grid provider_row;
        ColumnDefinition provider_column;
        provider_column.Width(GridLength{1.0, GridUnitType::Star});
        provider_row.ColumnDefinitions().Append(provider_column);
        ColumnDefinition action_column;
        action_column.Width(GridLength{0.0, GridUnitType::Auto});
        provider_row.ColumnDefinitions().Append(action_column);
        provider_row.ColumnSpacing(8.0);
        provider_row.Children().Append(configured);
        Grid::SetColumn(configured, 0);
        Button remove_provider;
        remove_provider.Content(box_value(strings.Get(L"Settings.AI.Provider.Remove")));
        remove_provider.Click([weak_ai, configured, ids](auto&&, auto&&) {
            const auto self = weak_ai.get();
            const int index = configured.SelectedIndex();
            if (!self || self->saving_ || index < 0 || static_cast<std::size_t>(index) >= ids.size()) {
                return;
            }
            AiSettings changes;
            changes.remove_provider = ids[static_cast<std::size_t>(index)];
            self->SaveAi(changes);
        });
        provider_row.Children().Append(remove_provider);
        Grid::SetColumn(remove_provider, 1);
        children.Append(provider_row);

        TextBox name_box;
        name_box.Header(box_value(strings.Get(L"Settings.AI.Provider.Name")));
        children.Append(name_box);
        TextBox url_box;
        url_box.Header(box_value(strings.Get(L"Settings.AI.Provider.BaseUrl")));
        children.Append(url_box);
        TextBox model_box;
        model_box.Header(box_value(strings.Get(L"Settings.AI.Provider.Model")));
        children.Append(model_box);
        PasswordBox key_box;
        key_box.Header(box_value(strings.Get(L"Settings.AI.Provider.ApiKey")));
        key_box.PlaceholderText(hstring{strings.Get(L"Settings.AI.Provider.KeyKeep")});
        children.Append(key_box);

        /* 切换服务商时回填已保存的名称、地址与模型；密钥不回显，留空即保持不变。 */
        const auto load_provider = [entries](int index, const TextBox& name, const TextBox& url, const TextBox& model,
                                             const PasswordBox& key) {
            if (index < 0 || static_cast<std::size_t>(index) >= entries.size()) {
                return;
            }
            const auto& provider = entries[static_cast<std::size_t>(index)];
            const auto* preset = spot::services::FindLlmPreset(provider.id);
            const auto pick = [](const char* stored, const std::string& fallback) {
                return spot::platform::FromUtf8(std::string{stored[0] != '\0' ? stored : fallback.c_str()});
            };
            const std::string id{provider.id};
            name.Text(hstring{pick(provider.name, preset != nullptr ? preset->display_name : id)});
            url.Text(hstring{pick(provider.base_url, preset != nullptr ? preset->base_url : std::string{})});
            model.Text(hstring{pick(provider.model, preset != nullptr ? preset->default_model : std::string{})});
            key.Password(L"");
        };
        load_provider(configured.SelectedIndex(), name_box, url_box, model_box, key_box);
        configured.SelectionChanged([load_provider, configured, name_box, url_box, model_box, key_box](auto&&, auto&&) {
            load_provider(configured.SelectedIndex(), name_box, url_box, model_box, key_box);
        });

        button(L"Settings.AI.Provider.Save", [weak_ai, configured, entries, name_box, url_box, model_box,
                                              key_box](auto&&, auto&&) {
            const auto self = weak_ai.get();
            if (!self || self->saving_) {
                return;
            }
            const int index = configured.SelectedIndex();
            if (index < 0 || static_cast<std::size_t>(index) >= entries.size()) {
                return;
            }
            const auto& current = entries[static_cast<std::size_t>(index)];
            const auto* preset = spot::services::FindLlmPreset(current.id);
            const auto utf8 = [](const winrt::hstring& value) {
                return spot::platform::ToUtf8(std::wstring_view{value});
            };
            const std::string name = utf8(name_box.Text());
            const std::string url = utf8(url_box.Text());
            const std::string model = utf8(model_box.Text());
            const std::string key = utf8(key_box.Password());

            spot_llm_provider entry = current;
            const std::string fallback_name =
                current.name[0] != '\0' ? std::string{current.name}
                                        : (preset != nullptr ? preset->display_name : std::string{current.id});
            std::snprintf(entry.name, sizeof(entry.name), "%s", name.empty() ? fallback_name.c_str() : name.c_str());
            const std::string format = preset != nullptr ? std::string{spot::services::LlmFormatName(preset->format)}
                                                         : std::string{current.format};
            std::snprintf(entry.format, sizeof(entry.format), "%s", format.c_str());
            const std::string base_url =
                !url.empty() ? url
                             : (current.base_url[0] != '\0' ? std::string{current.base_url}
                                                            : (preset != nullptr ? preset->base_url : std::string{}));
            std::snprintf(entry.base_url, sizeof(entry.base_url), "%s", base_url.c_str());
            const std::string model_value =
                !model.empty()
                    ? model
                    : (current.model[0] != '\0' ? std::string{current.model}
                                                : (preset != nullptr ? preset->default_model : std::string{}));
            std::snprintf(entry.model, sizeof(entry.model), "%s", model_value.c_str());
            if (entry.credential_target[0] == '\0') {
                std::snprintf(entry.credential_target, sizeof(entry.credential_target), "%s",
                              spot::services::LlmCredentialTarget(entry.id).c_str());
            }
            if (preset != nullptr) {
                entry.builtin = 1;
            }

            AiSettings changes;
            changes.upsert_provider = entry;
            changes.active_provider = entry.id;
            if (!key.empty()) {
                changes.credential = std::make_pair(std::string(entry.credential_target), key);
            }
            self->SaveAi(changes);
        });

        text(strings.Get(L"Settings.AI.Content.Title")).FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        text(strings.Get(L"Settings.AI.Content.Hint"));
        CheckBox content_enabled;
        content_enabled.Content(box_value(strings.Get(L"Settings.AI.Content.Enable")));
        content_enabled.IsChecked(config.ai_embeddings_enabled != 0);
        children.Append(content_enabled);
        ComboBox content_dirs;
        std::vector<std::string> content_dir_values;
        for (std::size_t i = 0; i < config.ai_content_dir_count; ++i) {
            content_dir_values.emplace_back(config.ai_content_dirs[i]);
            content_dirs.Items().Append(box_value(hstring{spot::platform::FromUtf8(config.ai_content_dirs[i])}));
        }
        if (!content_dir_values.empty()) {
            content_dirs.SelectedIndex(0);
        }
        children.Append(content_dirs);
        TextBox embedding_model;
        embedding_model.Header(box_value(strings.Get(L"Settings.AI.Content.Model")));
        embedding_model.Text(hstring{spot::platform::FromUtf8(config.ai_embedding_model)});
        children.Append(embedding_model);
        button(L"Settings.AI.Content.AddDir", [weak_ai](auto&&, auto&&) {
            if (auto self = weak_ai.get()) {
                self->PickContentDirectory();
            }
        });
        button(L"Settings.AI.Content.RemoveDir", [weak_ai, content_dirs, content_dir_values](auto&&, auto&&) {
            const auto self = weak_ai.get();
            const int index = content_dirs.SelectedIndex();
            if (!self || self->saving_ || index < 0 || static_cast<std::size_t>(index) >= content_dir_values.size()) {
                return;
            }
            auto dirs = content_dir_values;
            dirs.erase(dirs.begin() + index);
            AiSettings changes;
            changes.content_dirs = std::move(dirs);
            self->SaveAi(changes);
        });
        button(L"Settings.AI.Content.Save", [weak_ai, content_enabled, embedding_model](auto&&, auto&&) {
            const auto self = weak_ai.get();
            if (!self || self->saving_) {
                return;
            }
            AiSettings changes;
            changes.content_enabled = unbox_value_or<bool>(content_enabled.IsChecked(), false);
            changes.embedding_model = spot::platform::ToUtf8(std::wstring_view{embedding_model.Text()});
            self->SaveAi(changes);
        });

        const auto path = services.paths().model_dir;
        auto location = text(path.native());
        location.IsTextSelectionEnabled(true);
        button(L"Settings.AI.OpenModels", open_path(path));
        const auto output = text(strings.Get(L"Settings.Feature.Scanning"));
        output.IsTextSelectionEnabled(true);
        button(L"Settings.Feature.Refresh", [weak, path, output](auto&&, auto&&) {
            if (const auto self = weak.get()) {
                self->RefreshFolderContents(path, true, output);
            }
        });
        RefreshFolderContents(path, true, output);
    } else if (active_page_ == L"plugins") {
        const auto plugins = services.DiscoveredPlugins();
        text(strings.Get(L"Settings.Plugins.Title")).FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        text(strings.Get(L"Settings.Plugins.Hint"));
        if (plugins.empty()) {
            text(strings.Get(L"Settings.Plugins.Empty"));
        } else {
            ComboBox plugin_choice;
            std::vector<std::string> plugin_ids;
            int selected = -1;
            for (std::size_t i = 0; i < plugins.size(); ++i) {
                const auto& descriptor = plugins[i];
                plugin_ids.emplace_back(descriptor.id);
                const std::string label =
                    descriptor.display_name + " v" + descriptor.version + " (" + descriptor.id + ")";
                plugin_choice.Items().Append(box_value(hstring{spot::platform::FromUtf8(label)}));
                if (selected < 0 && services.IsPluginEnabled(descriptor.id)) {
                    selected = static_cast<int>(i);
                }
            }
            plugin_choice.SelectedIndex(selected >= 0 ? selected : 0);
            children.Append(plugin_choice);
            button(L"Settings.Plugins.Enable", [weak, plugin_choice, plugin_ids](auto&&, auto&&) {
                const auto self = weak.get();
                const int index = plugin_choice.SelectedIndex();
                if (!self || self->saving_ || index < 0 || static_cast<std::size_t>(index) >= plugin_ids.size()) {
                    return;
                }
                AiSettings changes;
                changes.plugin_toggle = std::make_pair(plugin_ids[static_cast<std::size_t>(index)], true);
                self->SaveAi(changes);
            });
            button(L"Settings.Plugins.Disable", [weak, plugin_choice, plugin_ids](auto&&, auto&&) {
                const auto self = weak.get();
                const int index = plugin_choice.SelectedIndex();
                if (!self || self->saving_ || index < 0 || static_cast<std::size_t>(index) >= plugin_ids.size()) {
                    return;
                }
                AiSettings changes;
                changes.plugin_toggle = std::make_pair(plugin_ids[static_cast<std::size_t>(index)], false);
                self->SaveAi(changes);
            });
        }
        button(L"Settings.Plugins.Rescan", [weak](auto&&, auto&&) {
            const auto self = weak.get();
            if (!self || self->saving_ || self->picking_) {
                return;
            }
            auto& app = AppServices::Instance();
            const spot_status status = app.RescanPlugins();
            if (self->closed_) {
                return;
            }
            self->RenderFeaturePage();
            if (self->feature_feedback_) {
                self->feature_feedback_.Text(hstring{app.strings().Get(
                    status == SPOT_OK ? L"Settings.Plugins.Rescanned" : spot::ui::StatusResourceKey(status))});
            }
        });
        const auto path = services.paths().plugin_dir;
        auto location = text(path.native());
        location.IsTextSelectionEnabled(true);
        button(L"Settings.Plugins.OpenFolder", open_path(path));
        const auto output = text(strings.Get(L"Settings.Feature.Scanning"));
        output.IsTextSelectionEnabled(true);
        button(L"Settings.Feature.Refresh", [weak, path, output](auto&&, auto&&) {
            if (const auto self = weak.get()) {
                self->RefreshFolderContents(path, false, output);
            }
        });
        RefreshFolderContents(path, false, output);
    } else if (active_page_ == L"websearch") {
        const auto& config = services.configuration().config();
        text(strings.Get(L"Settings.Web.Title")).FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        text(strings.Get(L"Settings.Web.Hint"));
        CheckBox web_enabled;
        web_enabled.Content(box_value(strings.Get(L"Settings.Web.Enable")));
        web_enabled.IsChecked(config.ai_web_search_enabled != 0);
        children.Append(web_enabled);
        CheckBox web_summary;
        web_summary.Content(box_value(strings.Get(L"Settings.Web.Summary")));
        web_summary.IsChecked(config.ai_web_search_summary != 0);
        children.Append(web_summary);
        button(L"Settings.Web.Save", [weak, web_enabled, web_summary](auto&&, auto&&) {
            const auto self = weak.get();
            if (!self || self->saving_) {
                return;
            }
            AiSettings changes;
            changes.web_search_enabled = unbox_value_or<bool>(web_enabled.IsChecked(), false);
            changes.web_search_summary = unbox_value_or<bool>(web_summary.IsChecked(), false);
            self->SaveAi(changes);
        });
        TextBox query;
        query.Header(box_value(strings.Get(L"Settings.Web.Query")));
        query.MaxLength(250);
        children.Append(query);
        button(L"Settings.Web.Open", [weak, query](auto&&, auto&&) {
            if (const auto self = weak.get()) {
                self->OpenWebQuery(TextOf(query.Text()));
            }
        });
        query.KeyDown([weak](IInspectable const& sender, Input::KeyRoutedEventArgs const& args) {
            if (args.Key() == Windows::System::VirtualKey::Enter) {
                args.Handled(true);
                if (const auto self = weak.get()) {
                    self->OpenWebQuery(TextOf(sender.as<TextBox>().Text()));
                }
            }
        });
    } else if (active_page_ == L"advanced") {
        const auto& config = services.configuration().config();
        const std::wstring version = spot::platform::FromUtf8(SPOT_VERSION_STRING);
        auto version_text = text(services.strings().Format(L"Settings.Update.Version", {version}));
        version_text.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        text(strings.Get(L"Settings.Update.Hint"));

        CheckBox update_enabled;
        update_enabled.Content(box_value(strings.Get(L"Settings.Update.Enable")));
        update_enabled.IsChecked(config.update_enabled != 0);
        children.Append(update_enabled);

        ComboBox update_channel;
        update_channel.Header(box_value(strings.Get(L"Settings.Update.Channel")));
        update_channel.Items().Append(box_value(strings.Get(L"Settings.Update.Stable")));
        update_channel.Items().Append(box_value(strings.Get(L"Settings.Update.Beta")));
        update_channel.SelectedIndex(std::string_view{config.update_channel} == "beta" ? 1 : 0);
        children.Append(update_channel);
        feature_choice_ = update_channel;

        TextBox update_manifest;
        update_manifest.Header(box_value(strings.Get(L"Settings.Update.Manifest")));
        update_manifest.MaxLength(SPOT_CONFIG_URL_MAX);
        update_manifest.Text(hstring{spot::platform::FromUtf8(config.update_manifest_url)});
        children.Append(update_manifest);

        feature_save_ =
            button(L"Settings.Update.SaveAndCheck", [weak, update_enabled, update_channel, update_manifest](
                                                        IInspectable const& sender, RoutedEventArgs const&) {
                const auto self = weak.get();
                if (!self || self->saving_ || self->picking_ || self->update_busy_) {
                    return;
                }
                if (auto control = sender.try_as<Button>()) {
                    control.IsEnabled(false);
                }
                const std::string channel = update_channel.SelectedIndex() == 1 ? "beta" : "stable";
                self->CheckForUpdates(true, unbox_value_or<bool>(update_enabled.IsChecked(), true), channel,
                                      spot::platform::ToUtf8(TextOf(update_manifest.Text())));
            });

        if (const auto available = services.available_update()) {
            auto available_text = text(services.strings().Format(L"Settings.Update.Available",
                                                                 {spot::platform::FromUtf8(available->version)}));
            available_text.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
            Button install;
            install.Content(box_value(
                services.strings().Format(L"Settings.Update.Install", {spot::platform::FromUtf8(available->version)})));
            install.Click([weak, release = *available](IInspectable const& sender, RoutedEventArgs const&) {
                if (const auto self = weak.get(); self && !self->update_busy_) {
                    if (auto control = sender.try_as<Button>()) {
                        control.IsEnabled(false);
                    }
                    self->InstallUpdate(release);
                }
            });
            children.Append(install);
        }

        update_feedback_ = text(L"");
        Automation::AutomationProperties::SetLiveSetting(update_feedback_,
                                                         Automation::Peers::AutomationLiveSetting::Polite);

        auto rollback_title = text(strings.Get(L"Settings.Update.Rollback.Title"));
        rollback_title.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        const auto cached = services.updates() ? services.updates()->CachedInstallers()
                                               : std::vector<spot::services::CachedInstaller>{};
        if (cached.empty()) {
            text(strings.Get(L"Settings.Update.Rollback.Empty"));
        } else {
            ComboBox rollback_choice;
            for (const auto& item : cached) {
                rollback_choice.Items().Append(box_value(hstring{spot::platform::FromUtf8(item.version)}));
            }
            rollback_choice.SelectedIndex(0);
            children.Append(rollback_choice);
            button(L"Settings.Update.Rollback.Button", [weak, rollback_choice, cached](IInspectable const& sender,
                                                                                       RoutedEventArgs const&) {
                const auto self = weak.get();
                const int index = rollback_choice.SelectedIndex();
                if (!self || self->update_busy_ || index < 0 || static_cast<std::size_t>(index) >= cached.size()) {
                    return;
                }
                if (auto control = sender.try_as<Button>()) {
                    control.IsEnabled(false);
                }
                self->RollbackTo(cached[static_cast<std::size_t>(index)].path,
                                 spot::platform::FromUtf8(cached[static_cast<std::size_t>(index)].version));
            });
        }

        auto diagnostics_title = text(strings.Get(L"Settings.Advanced.Diagnostics.Title"));
        diagnostics_title.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        text(strings.Get(L"Settings.Advanced.Diagnostics.Hint"));
        button(L"Settings.Advanced.Diagnostics.Export", [weak](IInspectable const& sender, RoutedEventArgs const&) {
            if (const auto self = weak.get(); self && !self->update_busy_) {
                if (auto control = sender.try_as<Button>()) {
                    control.IsEnabled(false);
                }
                self->CreateDiagnostics();
            }
        });

        auto location = text(services.paths().root.native());
        location.IsTextSelectionEnabled(true);
        button(L"Settings.Advanced.OpenData", open_path(services.paths().root));
        button(L"Settings.Advanced.OpenLogs", open_path(services.paths().log_dir));
        button(L"Settings.Advanced.CopyLogPath", [weak](auto&&, auto&&) {
            if (const auto self = weak.get()) {
                auto& app = AppServices::Instance();
                try {
                    using namespace Windows::ApplicationModel::DataTransfer;
                    DataPackage package;
                    package.SetText(hstring{app.paths().LogFile().native()});
                    Clipboard::SetContent(package);
                    self->feature_feedback_.Text(hstring{app.strings().Get(L"Settings.Advanced.Copied")});
                } catch (const hresult_error&) {
                    self->feature_feedback_.Text(hstring{app.strings().Get(L"Settings.Advanced.CopyFailed")});
                }
            }
        });
    }
    feature_feedback_ = text(L"");
    Automation::AutomationProperties::SetLiveSetting(feature_feedback_,
                                                     Automation::Peers::AutomationLiveSetting::Polite);
    UpdateSettingsControls();
}

winrt::fire_and_forget ManagerWindow::SaveInterface(InterfaceSettings changes) {
    if (saving_ || picking_) {
        co_return;
    }
    auto lifetime = get_strong();
    const auto page = active_page_;
    auto& services = AppServices::Instance();
    saving_ = true;
    UpdateSettingsControls();
    const bool general = page == L"general";
    if (const auto feedback = general ? hotkey_status_ : feature_feedback_) {
        feedback.Text(hstring{services.strings().Get(L"Settings.Saving")});
    }
    spot_status status = SPOT_ERR_INTERNAL;
    try {
        status = static_cast<spot_status>(co_await services.SaveInterfaceSettings(changes));
    } catch (const hresult_error&) {
    }
    saving_ = false;
    if (closed_) {
        co_return;
    }
    SyncThemeSelection();
    UpdateSettingsControls();
    if (active_page_ == page) {
        if (const auto feedback = general ? hotkey_status_ : feature_feedback_) {
            feedback.Text(hstring{
                services.strings().Get(status == SPOT_OK ? L"Settings.Saved" : spot::ui::StatusResourceKey(status))});
        }
    }
}

winrt::fire_and_forget ManagerWindow::RefreshFolderContents(std::filesystem::path path, bool models, TextBlock output) {
    auto lifetime = get_strong();
    output.Text(hstring{AppServices::Instance().strings().Get(L"Settings.Feature.Scanning")});
    const apartment_context ui;
    std::vector<std::wstring> entries;
    std::error_code error;
    co_await resume_background();
    for (auto it = std::filesystem::directory_iterator(path, error);
         !error && it != std::filesystem::directory_iterator{}; it.increment(error)) {
        std::error_code type_error;
        if (models ? it->is_regular_file(type_error) && _wcsicmp(it->path().extension().c_str(), L".gguf") == 0
                   : it->is_directory(type_error) ||
                         (it->is_regular_file(type_error) && _wcsicmp(it->path().extension().c_str(), L".dll") == 0)) {
            entries.push_back(it->path().filename().native());
            if (entries.size() == 50) {
                break;
            }
        }
    }
    std::ranges::sort(entries);
    co_await ui;
    if (closed_) {
        co_return;
    }
    const auto& strings = AppServices::Instance().strings();
    if (error || entries.empty()) {
        output.Text(hstring{strings.Get(error ? L"Settings.Feature.ReadFailed" : L"Settings.Feature.Empty")});
        co_return;
    }
    std::wstring names;
    for (const auto& entry : entries) {
        if (!names.empty()) {
            names += L'\n';
        }
        names += entry;
    }
    output.Text(hstring{names});
}

winrt::fire_and_forget ManagerWindow::OpenWebQuery(std::wstring query) {
    auto lifetime = get_strong();
    const auto& strings = AppServices::Instance().strings();
    if (query.find_first_not_of(L" \t\r\n") == std::wstring::npos) {
        feature_feedback_.Text(hstring{strings.Get(L"Settings.Web.Empty")});
        co_return;
    }
    bool opened = false;
    try {
        const auto url =
            L"https://www.bing.com/search?q=" + std::wstring{Windows::Foundation::Uri::EscapeComponent(query)};
        opened = co_await Windows::System::Launcher::LaunchUriAsync(Windows::Foundation::Uri{url});
    } catch (const hresult_error&) {
    }
    if (!closed_ && active_page_ == L"websearch") {
        feature_feedback_.Text(hstring{strings.Get(opened ? L"" : L"Settings.Feature.OpenFailed")});
    }
}

winrt::fire_and_forget ManagerWindow::CheckForUpdates(bool save_settings, bool enabled, std::string channel,
                                                      std::string manifest_url) {
    if (saving_ || picking_ || update_busy_) {
        co_return;
    }
    auto lifetime = get_strong();
    auto& services = AppServices::Instance();
    const auto alive = services.alive_token();
    update_busy_ = true;
    if (update_feedback_) {
        update_feedback_.Text(hstring{services.strings().Get(L"Settings.Update.Checking")});
    }

    if (save_settings) {
        saving_ = true;
        UpdateSettingsControls();
        UpdateSettings settings;
        settings.enabled = enabled;
        settings.channel = std::move(channel);
        settings.manifest_url = std::move(manifest_url);
        InterfaceSettings changes;
        changes.update = std::move(settings);
        spot_status status = SPOT_ERR_INTERNAL;
        try {
            status = static_cast<spot_status>(co_await services.SaveInterfaceSettings(std::move(changes)));
        } catch (const hresult_error&) {
        }
        saving_ = false;
        if (closed_ || !alive->load(std::memory_order_acquire)) {
            co_return;
        }
        UpdateSettingsControls();
        if (status != SPOT_OK) {
            update_busy_ = false;
            if (update_feedback_) {
                update_feedback_.Text(hstring{services.strings().Get(spot::ui::StatusResourceKey(status))});
            }
            co_return;
        }
        const auto& config = services.configuration().config();
        manifest_url = config.update_manifest_url;
        channel = config.update_channel;
    }

    if (manifest_url.empty()) {
        update_busy_ = false;
        if (update_feedback_) {
            update_feedback_.Text(hstring{services.strings().Get(L"Settings.Update.NotConfigured")});
        }
        co_return;
    }
    auto updates = services.updates();
    if (!updates) {
        update_busy_ = false;
        co_return;
    }

    const apartment_context ui;
    co_await resume_background();
    auto result = updates->CheckForUpdate(manifest_url, channel);
    co_await ui;
    update_busy_ = false;
    if (closed_ || !alive->load(std::memory_order_acquire)) {
        co_return;
    }

    if (result.status != SPOT_OK) {
        SPOT_LOG_WARN("检查更新失败：%s", result.error.c_str());
        services.SetAvailableUpdate(std::nullopt);
    } else {
        services.SetAvailableUpdate(result.available ? std::optional<spot::services::UpdateRelease>{result.release}
                                                     : std::nullopt);
    }
    if (active_page_ == L"advanced") {
        RenderFeaturePage();
    }
    if (!update_feedback_) {
        co_return;
    }
    if (result.status != SPOT_OK) {
        update_feedback_.Text(hstring{services.strings().Get(spot::ui::StatusResourceKey(result.status))});
    } else if (!result.available) {
        update_feedback_.Text(hstring{services.strings().Get(L"Settings.Update.UpToDate")});
    }
}

winrt::fire_and_forget ManagerWindow::InstallUpdate(spot::services::UpdateRelease release) {
    if (update_busy_) {
        co_return;
    }
    auto lifetime = get_strong();
    auto& services = AppServices::Instance();
    auto updates = services.updates();
    if (!updates) {
        co_return;
    }
    const auto alive = services.alive_token();
    update_busy_ = true;
    if (update_feedback_) {
        update_feedback_.Text(hstring{services.strings().Get(L"Settings.Update.Downloading")});
    }

    const apartment_context ui;
    co_await resume_background();
    auto download = updates->Download(release);
    co_await ui;
    if (closed_ || !alive->load(std::memory_order_acquire)) {
        co_return;
    }
    if (download.status != SPOT_OK) {
        SPOT_LOG_WARN("更新包下载失败：%s", download.error.c_str());
        update_busy_ = false;
        RenderFeaturePage();
        if (update_feedback_) {
            update_feedback_.Text(hstring{services.strings().Get(spot::ui::StatusResourceKey(download.status))});
        }
        co_return;
    }

    std::string error;
    if (!updates->LaunchInstaller(download.path, &error)) {
        SPOT_LOG_WARN("启动更新安装器失败：%s", error.c_str());
        update_busy_ = false;
        RenderFeaturePage();
        if (update_feedback_) {
            update_feedback_.Text(hstring{services.strings().Get(L"Settings.Update.InstallFailed")});
        }
        co_return;
    }
    services.RequestExit();
}

winrt::fire_and_forget ManagerWindow::RollbackTo(std::filesystem::path installer, std::wstring version) {
    if (update_busy_) {
        co_return;
    }
    auto lifetime = get_strong();
    auto& services = AppServices::Instance();
    auto updates = services.updates();
    if (!updates) {
        co_return;
    }
    update_busy_ = true;
    SPOT_LOG_INFO("回滚到 %s", spot::platform::ToUtf8(version).c_str());
    std::string error;
    if (!updates->LaunchInstaller(installer, &error)) {
        SPOT_LOG_WARN("启动回滚安装器失败：%s", error.c_str());
        update_busy_ = false;
        RenderFeaturePage();
        if (update_feedback_) {
            update_feedback_.Text(hstring{services.strings().Get(L"Settings.Update.InstallFailed")});
        }
        co_return;
    }
    services.RequestExit();
}

winrt::fire_and_forget ManagerWindow::CreateDiagnostics() {
    if (update_busy_) {
        co_return;
    }
    auto lifetime = get_strong();
    auto& services = AppServices::Instance();
    const auto alive = services.alive_token();
    update_busy_ = true;
    if (update_feedback_) {
        update_feedback_.Text(hstring{services.strings().Get(L"Settings.Advanced.Diagnostics.Busy")});
    }
    const auto paths = services.paths();
    const apartment_context ui;
    co_await resume_background();
    const auto bundle = spot::platform::CreateDiagnosticsBundle(paths, SPOT_VERSION_STRING);
    co_await ui;
    if (closed_ || !alive->load(std::memory_order_acquire)) {
        co_return;
    }
    update_busy_ = false;
    if (bundle.status == SPOT_OK) {
        spot::platform::OpenWithShell(bundle.path);
    }
    RenderFeaturePage();
    if (update_feedback_) {
        update_feedback_.Text(
            hstring{services.strings().Get(bundle.status == SPOT_OK ? L"Settings.Advanced.Diagnostics.Done"
                                                                    : L"Settings.Advanced.Diagnostics.Failed")});
    }
}

void ManagerWindow::OnNavigationSelectionChanged(IInspectable const&,
                                                 NavigationViewSelectionChangedEventArgs const& args) {
    auto const selected = args.SelectedItem();
    if (!selected) {
        return;
    }
    if (auto item = selected.try_as<NavigationViewItem>()) {
        ShowPage(TagOf(item));
    }
}

} // namespace SpotSearching
