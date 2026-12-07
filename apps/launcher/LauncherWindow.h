#pragma once

#include <memory>
#include <vector>

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Windows.Foundation.h>

#include "icon_provider.h"
#include "spot/ui/launcher_view_model.h"
#include "theme.h"

namespace SpotSearching {

/*
 * Launcher 窗口：Spotlight 风格的无标题栏搜索面板。
 * 布局来自 xaml\LauncherWindow.xaml（运行时载入），事件在构造函数里用 C++ 绑定。
 *
 * 窗口从不销毁：隐藏用 AppWindow.Hide，快捷键/托盘再 AppWindow.Show，
 * 这样应用可以在没有可见窗口时继续驻留托盘。
 *
 * 继承 implements 让 {this, &Method} 形式的事件处理器持有弱引用。
 */
struct LauncherWindow : winrt::implements<LauncherWindow, winrt::Windows::Foundation::IInspectable> {
    LauncherWindow();

    /* 显示并聚焦搜索框；已显示时保持焦点。 */
    void Show();

    /* 隐藏并清空查询，下次打开是干净状态。 */
    void Hide();

    /* 主题只作用于本窗口的根元素，系统材质不可用时同时切换兜底底色。 */
    void ApplyTheme(ThemeChoice choice);

    winrt::Microsoft::UI::Xaml::Window window() const noexcept {
        return window_;
    }

  private:
    void ApplyChrome();
    void ApplyLocalizedText();
    void BindEvents();
    void BuildMotion();
    void PlayEntranceAnimation();
    void RenderItems(std::vector<spot::ui::LauncherItem> const& items);
    void InvokeSelection(int index);

    void OnQueryTextChanged(winrt::Windows::Foundation::IInspectable const& sender,
                            winrt::Microsoft::UI::Xaml::Controls::TextChangedEventArgs const& args);
    void OnQueryKeyDown(winrt::Windows::Foundation::IInspectable const& sender,
                        winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
    void OnResultClicked(winrt::Windows::Foundation::IInspectable const& sender,
                         winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& args);
    void OnActivated(winrt::Windows::Foundation::IInspectable const& sender,
                     winrt::Microsoft::UI::Xaml::WindowActivatedEventArgs const& args);

    winrt::Microsoft::UI::Xaml::Window window_{nullptr};
    winrt::Microsoft::UI::Xaml::FrameworkElement root_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBox query_box_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ListView results_list_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel empty_state_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock empty_state_text_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock footer_hint_{nullptr};

    winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard entrance_storyboard_{nullptr};
    bool has_backdrop_ = false;

    std::shared_ptr<spot::ui::LauncherViewModel> view_model_;
    IconProvider icons_;
};

} // namespace SpotSearching
