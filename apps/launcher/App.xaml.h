#pragma once

#include "App.xaml.g.h"

namespace winrt::SpotSearching::implementation {

struct App : AppT<App> {
    App();

    void OnLaunched(winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs const& args);

  private:
    bool EnsureSingleInstance();

    winrt::Microsoft::UI::Xaml::Window window_{nullptr};
    HANDLE single_instance_mutex_{nullptr};
};

} // namespace winrt::SpotSearching::implementation

namespace winrt::SpotSearching::factory_implementation {

struct App : AppT<App, implementation::App> {};

} // namespace winrt::SpotSearching::factory_implementation
