#include "shell_common.h"

#include "ManagerWindow.h"

#include <charconv>
#include <chrono>
#include <string>

#include <shobjidl.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.Storage.Pickers.h>
#include <winrt/Windows.UI.ViewManagement.h>

#include "app_services.h"
#include "spot/platform/file_catalog.h"
#include "spot/platform/shell_events.h"
#include "spot/platform/utf.h"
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
    page_placeholder_ = FindNamed<TextBlock>(root_, L"PagePlaceholder");

    general_panel_ = FindNamed<StackPanel>(root_, L"GeneralPanel");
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
    ApplyLocalizedNavigation();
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

    if (!has_backdrop_) {
        if (auto panel = root_.try_as<Panel>()) {
            panel.Background(SolidColorBrush{FallbackSurfaceColor(choice)});
        }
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

    page_placeholder_.Text(hstring{strings.Get(L"Manager.Placeholder")});
    hotkey_label_.Text(hstring{strings.Get(L"Manager.general.Hotkey.Label")});
    hotkey_save_button_.Content(box_value(strings.Get(L"Manager.general.Hotkey.Save")));
    hotkey_hint_.Text(hstring{strings.Get(L"Manager.general.Hotkey.Hint")});
    theme_label_.Text(hstring{strings.Get(L"Manager.general.Theme.Label")});
    theme_hint_.Text(hstring{strings.Get(L"Manager.general.Theme.Hint")});
    theme_system_item_.Content(box_value(strings.Get(L"Manager.general.Theme.System")));
    theme_light_item_.Content(box_value(strings.Get(L"Manager.general.Theme.Light")));
    theme_dark_item_.Content(box_value(strings.Get(L"Manager.general.Theme.Dark")));
}

void ManagerWindow::ShowPage(std::wstring const& tag) {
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
    page_placeholder_.Visibility(is_general || is_index || is_search ? Visibility::Collapsed : Visibility::Visible);
    index_timer_.Stop();
    if (is_general) {
        LoadGeneralPage();
    } else if (is_index) {
        LoadIndexDirectories();
        RefreshIndexStatus();
        index_timer_.Start();
    } else if (is_search && !saving_) {
        const auto limit = AppServices::Instance().configuration().config().max_results;
        result_limit_.Text(hstring{std::to_wstring(limit)});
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

void ManagerWindow::PlayPageAnimation() {
    if (!Windows::UI::ViewManagement::UISettings{}.AnimationsEnabled()) {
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
    if (!AppServices::Instance().ApplyTheme(choice)) {
        SyncThemeSelection();
    }
}

void ManagerWindow::BindSearchSettings() {
    auto& services = AppServices::Instance();
    const auto& strings = services.strings();
    const auto label = [&](const wchar_t* name, const wchar_t* key) {
        auto text = FindNamed<TextBlock>(root_, name);
        text.Text(hstring{strings.Get(key)});
        return text;
    };
    const auto button = [&](const wchar_t* name, const wchar_t* key) {
        auto control = FindNamed<Button>(root_, name);
        control.Content(box_value(strings.Get(key)));
        return control;
    };
    index_panel_ = FindNamed<StackPanel>(root_, L"IndexPanel");
    search_panel_ = FindNamed<StackPanel>(root_, L"SearchPanel");
    index_state_ = FindNamed<TextBlock>(root_, L"IndexState");
    index_count_ = FindNamed<TextBlock>(root_, L"IndexCount");
    custom_locations_ = FindNamed<ListView>(root_, L"CustomLocations");
    index_feedback_ = FindNamed<TextBlock>(root_, L"IndexFeedback");
    search_feedback_ = FindNamed<TextBlock>(root_, L"SearchFeedback");
    result_limit_ = FindNamed<TextBox>(root_, L"ResultLimit");
    index_pause_ = button(L"IndexPause", L"Settings.Index.Pause");
    index_rebuild_ = button(L"IndexRebuild", L"Settings.Index.Rebuild");
    add_location_ = button(L"AddLocation", L"Settings.Index.Add");
    remove_location_ = button(L"RemoveLocation", L"Settings.Index.Remove");
    save_result_limit_ = button(L"SaveResultLimit", L"Manager.general.Hotkey.Save");

    label(L"DefaultLocationsLabel", L"Settings.Index.Default");
    const auto custom_label = label(L"CustomLocationsLabel", L"Settings.Index.Custom");
    const auto limit_label = label(L"ResultLimitLabel", L"Settings.Search.Limit");
    const auto limit_hint = label(L"ResultLimitHint", L"Settings.Search.LimitHint");
    Automation::AutomationProperties::SetLabeledBy(custom_locations_, custom_label);
    Automation::AutomationProperties::SetLabeledBy(result_limit_, limit_label);
    Automation::AutomationProperties::SetHelpText(result_limit_, limit_hint.Text());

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
    if (unbox_value<hstring>(index_pause_.Content()) != pause_text) {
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
    save_result_limit_.IsEnabled(idle);
    hotkey_save_button_.IsEnabled(idle);
    theme_box_.IsEnabled(idle);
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
    try {
        status = static_cast<spot_status>(co_await services.SaveSearchSettings(max_results, std::move(directories)));
    } catch (const hresult_error&) {
    }
    saving_ = false;
    if (closed_) {
        co_return;
    }
    feedback.Text(
        hstring{AppServices::Instance().strings().Get(status == SPOT_OK ? L"Settings.Saved" : L"Settings.SaveFailed")});
    if (status == SPOT_OK && update_index) {
        LoadIndexDirectories();
        RefreshIndexStatus();
    } else if (status == SPOT_OK) {
        result_limit_.Text(hstring{std::to_wstring(max_results)});
    }
    UpdateSettingsControls();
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
