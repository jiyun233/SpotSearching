#include "shell_common.h"

#include "ManagerWindow.h"

#include <string>

#include "app_services.h"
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

    nav_.SelectionChanged({this, &ManagerWindow::OnNavigationSelectionChanged});

    ApplyLocalizedNavigation();

    if (nav_.MenuItems().Size() > 0) {
        auto first = nav_.MenuItems().GetAt(0);
        nav_.SelectedItem(first);
    }
}

void ManagerWindow::Activate() {
    window_.Activate();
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
}

void ManagerWindow::ShowPage(std::wstring const& tag) {
    auto const& strings = ::SpotSearching::AppServices::Instance().strings();

    const std::wstring title_key = L"Manager." + tag + L".Title";
    const std::wstring description_key = L"Manager." + tag + L".Description";

    page_title_.Text(hstring{strings.Get(title_key)});
    page_description_.Text(hstring{strings.Get(description_key)});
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
