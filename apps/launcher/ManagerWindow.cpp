#include "shell_common.h"

#include "ManagerWindow.h"

#include <string>

#include "app_services.h"
#include "spot/platform/shell_events.h"
#include "spot/platform/utf.h"
#include "window_utils.h"
#include "xaml_loader.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace SpotSearching {
namespace {

std::wstring TagOf(NavigationViewItem const& item) {
    const hstring tag = unbox_value_or<hstring>(item.Tag(), L"");
    return std::wstring{tag.c_str(), tag.size()};
}

std::wstring TextOf(hstring const& text) {
    return std::wstring{text.c_str(), text.size()};
}

} // namespace

ManagerWindow::ManagerWindow() {
    auto const root = LoadXamlLayout(L"ManagerWindow.xaml");

    window_ = Window{};
    window_.Title(L"SpotSearching");
    window_.Content(root);
    window_.AppWindow().Resize({960, 640});

    nav_ = root.as<NavigationView>();
    page_title_ = FindNamed<TextBlock>(root, L"PageTitle");
    page_description_ = FindNamed<TextBlock>(root, L"PageDescription");
    page_placeholder_ = FindNamed<TextBlock>(root, L"PagePlaceholder");

    general_panel_ = FindNamed<StackPanel>(root, L"GeneralPanel");
    hotkey_label_ = FindNamed<TextBlock>(root, L"HotkeyLabel");
    hotkey_box_ = FindNamed<TextBox>(root, L"HotkeyBox");
    hotkey_save_button_ = FindNamed<Button>(root, L"HotkeySaveButton");
    hotkey_hint_ = FindNamed<TextBlock>(root, L"HotkeyHint");
    hotkey_status_ = FindNamed<TextBlock>(root, L"HotkeyStatus");

    nav_.SelectionChanged({this, &ManagerWindow::OnNavigationSelectionChanged});
    hotkey_save_button_.Click({this, &ManagerWindow::OnSaveHotkey});

    ApplyLocalizedNavigation();

    if (nav_.MenuItems().Size() > 0) {
        auto first = nav_.MenuItems().GetAt(0);
        nav_.SelectedItem(first);
    }
}

void ManagerWindow::Activate() {
    window_.Activate();
    ForceForeground(WindowHandleOf(window_));
}

void ManagerWindow::ApplyLocalizedNavigation() {
    auto const& strings = ::SpotSearching::AppServices::Instance().strings();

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
