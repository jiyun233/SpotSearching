#pragma once

#include "LauncherWindow.g.h"

#include <memory>
#include <vector>

#include "spot/ui/launcher_view_model.h"

namespace winrt::SpotSearching::implementation {

struct LauncherWindow : LauncherWindowT<LauncherWindow> {
    LauncherWindow();

    void OnQueryTextChanged(winrt::Windows::Foundation::IInspectable const& sender,
                            winrt::Microsoft::UI::Xaml::Controls::TextChangedEventArgs const& args);
    void OnQueryKeyDown(winrt::Windows::Foundation::IInspectable const& sender,
                        winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
    void OnResultClicked(winrt::Windows::Foundation::IInspectable const& sender,
                         winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& args);
    void OnManageClicked(winrt::Windows::Foundation::IInspectable const& sender,
                         winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

  private:
    void RenderItems(std::vector<spot::ui::LauncherItem> const& items);
    void UpdateStatus(std::size_t count);
    void InvokeSelection(int index);

    std::shared_ptr<spot::ui::LauncherViewModel> view_model_;
    winrt::Microsoft::UI::Xaml::Window manager_window_{nullptr};
};

} // namespace winrt::SpotSearching::implementation

namespace winrt::SpotSearching::factory_implementation {

struct LauncherWindow : LauncherWindowT<LauncherWindow, implementation::LauncherWindow> {};

} // namespace winrt::SpotSearching::factory_implementation
