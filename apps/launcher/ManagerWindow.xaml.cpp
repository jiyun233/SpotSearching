#include "pch.h"

#include "ManagerWindow.xaml.h"

#include <string>

#include "app_services.h"

#if __has_include("ManagerWindow.g.cpp")
#include "ManagerWindow.g.cpp"
#endif

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace winrt::SpotSearching::implementation {
namespace {

std::wstring TagOf(NavigationViewItem const &item)
{
    const hstring tag = unbox_value_or<hstring>(item.Tag(), L"");
    return std::wstring{tag.c_str(), tag.size()};
}

} // namespace

ManagerWindow::ManagerWindow()
{
    InitializeComponent();
    Title(L"SpotSearching");
    AppWindow().Resize({960, 640});

    ApplyLocalizedNavigation();

    if (Nav().MenuItems().Size() > 0) {
        auto first = Nav().MenuItems().GetAt(0);
        Nav().SelectedItem(first);
        ShowPage(TagOf(first.as<NavigationViewItem>()));
    }
}

void ManagerWindow::ApplyLocalizedNavigation()
{
    auto &services = ::SpotSearching::AppServices::Instance();
    auto &strings = services.strings();

    for (auto const &entry : Nav().MenuItems()) {
        auto item = entry.try_as<NavigationViewItem>();
        if (!item) {
            continue;
        }
        const std::wstring key = L"Nav." + TagOf(item);
        item.Content(box_value(strings.Get(key)));
    }

    PagePlaceholder().Text(strings.Get(L"Manager.Placeholder"));
}

void ManagerWindow::ShowPage(std::wstring const &tag)
{
    auto &strings = ::SpotSearching::AppServices::Instance().strings();

    const std::wstring title_key = L"Manager." + tag + L".Title";
    const std::wstring description_key = L"Manager." + tag + L".Description";

    PageTitle().Text(hstring{strings.Get(title_key)});
    PageDescription().Text(hstring{strings.Get(description_key)});
}

void ManagerWindow::OnNavigationSelectionChanged(NavigationView const &,
                                                 NavigationViewSelectionChangedEventArgs const &args)
{
    auto const selected = args.SelectedItem();
    if (!selected) {
        return;
    }
    if (auto item = selected.try_as<NavigationViewItem>()) {
        ShowPage(TagOf(item));
    }
}

} // namespace winrt::SpotSearching::implementation
