#pragma once

#include <memory>
#include <vector>

#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Windows.Foundation.h>

#include "ManagerWindow.h"
#include "spot/ui/launcher_view_model.h"

namespace SpotSearching {

/*
 * Launcher 窗口：布局来自 xaml\LauncherWindow.xaml（运行时载入），
 * 控件按 x:Name 取回，事件在构造函数里用 C++ 绑定。
 *
 * 继承 implements 让 {this, &Method} 形式的事件处理器持有弱引用，
 * 窗口对象销毁后回调不会悬空。
 */
struct LauncherWindow : winrt::implements<LauncherWindow, winrt::Windows::Foundation::IInspectable> {
    LauncherWindow();

    void Activate();

    winrt::Microsoft::UI::Xaml::Window window() const noexcept {
        return window_;
    }

  private:
    void BindEvents();
    void ApplyLocalizedText();
    void RenderItems(std::vector<spot::ui::LauncherItem> const& items);
    void UpdateStatus(std::size_t count);
    void InvokeSelection(int index);

    void OnQueryTextChanged(winrt::Windows::Foundation::IInspectable const& sender,
                            winrt::Microsoft::UI::Xaml::Controls::TextChangedEventArgs const& args);
    void OnQueryKeyDown(winrt::Windows::Foundation::IInspectable const& sender,
                        winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
    void OnResultClicked(winrt::Windows::Foundation::IInspectable const& sender,
                         winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& args);
    void OnManageClicked(winrt::Windows::Foundation::IInspectable const& sender,
                         winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnClosed(winrt::Windows::Foundation::IInspectable const& sender,
                  winrt::Microsoft::UI::Xaml::WindowEventArgs const& args);

    winrt::Microsoft::UI::Xaml::Window window_{nullptr};
    winrt::Microsoft::UI::Xaml::FrameworkElement root_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock headline_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBox query_box_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ListView results_list_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock empty_state_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock status_text_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button manage_button_{nullptr};

    std::shared_ptr<spot::ui::LauncherViewModel> view_model_;
    winrt::com_ptr<ManagerWindow> manager_;
};

} // namespace SpotSearching
