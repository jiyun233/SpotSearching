#include "shell_common.h"

#include "ManagerWindow.h"

#include <chrono>
#include <string>

#include <winrt/Microsoft.UI.Xaml.Media.h>

#include "app_services.h"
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
    general_panel_.Visibility(is_general ? Visibility::Visible : Visibility::Collapsed);
    page_placeholder_.Visibility(is_general ? Visibility::Collapsed : Visibility::Visible);
    if (is_general) {
        LoadGeneralPage();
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
    ::SpotSearching::AppServices::Instance().ApplyTheme(choice);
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
