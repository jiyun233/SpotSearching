#pragma once

#include "ManagerWindow.g.h"

#include <string>

namespace winrt::SpotSearching::implementation {

struct ManagerWindow : ManagerWindowT<ManagerWindow> {
    ManagerWindow();

    void OnNavigationSelectionChanged(
        winrt::Microsoft::UI::Xaml::Controls::NavigationView const& sender,
        winrt::Microsoft::UI::Xaml::Controls::NavigationViewSelectionChangedEventArgs const& args);

  private:
    void ApplyLocalizedNavigation();
    void ShowPage(std::wstring const& tag);
};

} // namespace winrt::SpotSearching::implementation

namespace winrt::SpotSearching::factory_implementation {

struct ManagerWindow : ManagerWindowT<ManagerWindow, implementation::ManagerWindow> {};

} // namespace winrt::SpotSearching::factory_implementation
