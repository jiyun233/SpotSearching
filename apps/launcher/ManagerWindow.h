#pragma once

#include <string>

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Windows.Foundation.h>

#include "theme.h"

namespace SpotSearching {

/*
 * 管理窗口：布局来自 xaml\ManagerWindow.xaml（运行时载入）。
 * 使用 Mica 材质 + 自定义标题栏（拖动区是 XAML 里的 TitleBarDragArea）。
 * 「常规」页已接入全局快捷键与主题，其余分区仍是占位（P6 继续补）。
 */
struct ManagerWindow : winrt::implements<ManagerWindow, winrt::Windows::Foundation::IInspectable> {
    ManagerWindow();

    void Activate();

    /* 应用到本窗口：根元素主题、标题栏按钮配色、系统材质缺失时的兜底底色。 */
    void ApplyTheme(ThemeChoice choice);

    winrt::Microsoft::UI::Xaml::Window window() const noexcept {
        return window_;
    }

  private:
    void ApplyChrome();
    void ApplyLocalizedNavigation();
    void ShowPage(std::wstring const& tag);
    void LoadGeneralPage();
    void PlayPageAnimation();
    void SyncThemeSelection();

    void OnNavigationSelectionChanged(
        winrt::Windows::Foundation::IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Controls::NavigationViewSelectionChangedEventArgs const& args);
    void OnSaveHotkey(winrt::Windows::Foundation::IInspectable const& sender,
                      winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnThemeSelectionChanged(winrt::Windows::Foundation::IInspectable const& sender,
                                 winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);

    winrt::Microsoft::UI::Xaml::Window window_{nullptr};
    winrt::Microsoft::UI::Xaml::FrameworkElement root_{nullptr};
    winrt::Microsoft::UI::Xaml::FrameworkElement title_bar_drag_area_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock app_title_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::NavigationView nav_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel page_host_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock page_title_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock page_description_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock page_placeholder_{nullptr};

    winrt::Microsoft::UI::Xaml::Controls::StackPanel general_panel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock hotkey_label_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBox hotkey_box_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button hotkey_save_button_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock hotkey_hint_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock hotkey_status_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock theme_label_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock theme_hint_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ComboBox theme_box_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ComboBoxItem theme_system_item_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ComboBoxItem theme_light_item_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ComboBoxItem theme_dark_item_{nullptr};

    winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard page_storyboard_{nullptr};
    bool has_backdrop_ = false;
    /* LoadGeneralPage/SyncThemeSelection 回填下拉框时会再次触发 SelectionChanged。 */
    bool suppress_theme_event_ = false;
};

} // namespace SpotSearching
