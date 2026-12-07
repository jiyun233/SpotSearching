#pragma once

#include <string>

#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Windows.Foundation.h>

namespace SpotSearching {

/*
 * 管理窗口：布局来自 xaml\ManagerWindow.xaml（运行时载入）。
 * 当前只是 9 个设置分区的占位页面（P6 再补真实控件）。
 */
struct ManagerWindow : winrt::implements<ManagerWindow, winrt::Windows::Foundation::IInspectable> {
    ManagerWindow();

    void Activate();

    winrt::Microsoft::UI::Xaml::Window window() const noexcept {
        return window_;
    }

  private:
    void ApplyLocalizedNavigation();
    void ShowPage(std::wstring const& tag);

    void OnNavigationSelectionChanged(
        winrt::Windows::Foundation::IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Controls::NavigationViewSelectionChangedEventArgs const& args);

    winrt::Microsoft::UI::Xaml::Window window_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::NavigationView nav_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock page_title_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock page_description_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock page_placeholder_{nullptr};
};

} // namespace SpotSearching
