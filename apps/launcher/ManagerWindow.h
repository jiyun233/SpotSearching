#pragma once

#include <string>

#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Windows.Foundation.h>

namespace SpotSearching {

/*
 * 管理窗口：布局来自 xaml\ManagerWindow.xaml（运行时载入）。
 * 「常规」页已接入全局快捷键设置，其余分区仍是占位（P6 继续补）。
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
    void LoadGeneralPage();

    void OnNavigationSelectionChanged(
        winrt::Windows::Foundation::IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Controls::NavigationViewSelectionChangedEventArgs const& args);
    void OnSaveHotkey(winrt::Windows::Foundation::IInspectable const& sender,
                      winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

    winrt::Microsoft::UI::Xaml::Window window_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::NavigationView nav_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock page_title_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock page_description_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock page_placeholder_{nullptr};

    winrt::Microsoft::UI::Xaml::Controls::StackPanel general_panel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock hotkey_label_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBox hotkey_box_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button hotkey_save_button_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock hotkey_hint_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock hotkey_status_{nullptr};
};

} // namespace SpotSearching
