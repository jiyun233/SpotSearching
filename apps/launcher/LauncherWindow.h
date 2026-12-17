#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <winrt/Microsoft.UI.Composition.SystemBackdrops.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.h>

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

    /* 退出前停止回填与图标线程，早于服务和日志释放。 */
    void Shutdown();

    /* 主题只作用于本窗口的根元素，系统材质不可用时同时切换兜底底色。 */
    void ApplyTheme(ThemeChoice choice);
    void ApplyLocalizedText();

    winrt::Microsoft::UI::Xaml::Window window() const noexcept {
        return window_;
    }

  private:
    void ApplyChrome();
    bool TryApplyThinAcrylic();
    void BindEvents();
    void TogglePreview();
    void ClosePreview(bool refresh_results = true);
    void UpdatePreviewButton();
    winrt::fire_and_forget LoadPreview();
    void BuildMotion();
    void StopPanelAnimation();
    void PlayEntranceAnimation();
    void PlayHideAnimation();
    void ActuallyHide();
    void SetVisible(bool visible);
    struct ResultTile {
        winrt::Microsoft::UI::Xaml::Controls::Button button{nullptr};
        winrt::Microsoft::UI::Xaml::Controls::Image icon{nullptr};
        winrt::Microsoft::UI::Xaml::Controls::TextBlock title{nullptr};
        winrt::Microsoft::UI::Xaml::Controls::TextBlock subtitle{nullptr};
        winrt::Microsoft::UI::Xaml::Controls::TextBlock badge{nullptr};
        winrt::Microsoft::UI::Xaml::Controls::Border highlight{nullptr};
        winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard motion{nullptr};
        std::size_t section = 0;
    };
    struct ResultSection {
        winrt::Microsoft::UI::Xaml::Controls::TextBlock title{nullptr};
        winrt::Microsoft::UI::Xaml::FrameworkElement container{nullptr};
        winrt::Microsoft::UI::Xaml::Controls::Grid grid{nullptr};
        winrt::Microsoft::UI::Xaml::Controls::Border divider{nullptr};
    };
    void BuildResultSections();
    ResultTile CreateResultTile();
    void WarmResultTiles();
    void RenderItems(std::vector<spot::ui::LauncherItem> const& items);
    void DetachTile(ResultTile const& tile);
    void SelectResult(std::optional<std::size_t> index, bool scroll = false);
    void AnimateTile(ResultTile& tile, bool selected, bool animate);
    void MoveGridSelection(winrt::Windows::System::VirtualKey key);
    std::optional<std::size_t> ResultIndex(winrt::Windows::Foundation::IInspectable const& sender) const;
    void AnimateFocusGlow(bool focused);
    void AnimateEmptyState();
    void SetSearchProgress(bool busy, bool ai);
    void UpdateSearchProgress();
    bool IsAiQuery(std::wstring_view query) const;
    bool WebSearchEnabled() const;
    void InvokeSelection(std::optional<std::size_t> index);

    void OnQueryTextChanged(winrt::Windows::Foundation::IInspectable const& sender,
                            winrt::Microsoft::UI::Xaml::Controls::TextChangedEventArgs const& args);
    void OnQueryKeyDown(winrt::Windows::Foundation::IInspectable const& sender,
                        winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
    void OnQueryGotFocus(winrt::Windows::Foundation::IInspectable const& sender,
                         winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnQueryLostFocus(winrt::Windows::Foundation::IInspectable const& sender,
                          winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnResultClicked(winrt::Windows::Foundation::IInspectable const& sender,
                         winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnResultDoubleTapped(winrt::Windows::Foundation::IInspectable const& sender,
                              winrt::Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const& args);
    void OnActivated(winrt::Windows::Foundation::IInspectable const& sender,
                     winrt::Microsoft::UI::Xaml::WindowActivatedEventArgs const& args);

    winrt::Microsoft::UI::Xaml::Window window_{nullptr};
    winrt::Microsoft::UI::Xaml::FrameworkElement root_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Border query_glow_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Border results_separator_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBox query_box_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ProgressRing search_progress_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ScrollViewer results_scroll_{nullptr};
    winrt::Microsoft::UI::Xaml::DataTemplate result_tile_template_{nullptr};
    std::array<ResultSection, 4> sections_;
    winrt::Microsoft::UI::Xaml::Controls::StackPanel empty_state_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock empty_state_text_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock footer_hint_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Grid preview_panel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button preview_button_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock preview_title_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock preview_status_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock preview_text_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ScrollViewer preview_scroll_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Image preview_image_{nullptr};
    std::wstring preview_target_;
    const wchar_t* preview_status_key_ = L"";
    bool preview_loading_ = false;
    bool preview_results_changed_ = false;

    winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard entrance_storyboard_{nullptr};
    winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard hide_storyboard_{nullptr};
    winrt::Microsoft::UI::Xaml::Media::CompositeTransform panel_transform_{nullptr};

    /* Thin 亚克力控制器：比 XAML 内置材质更透，更接近 Spotlight 的玻璃感。 */
    winrt::Microsoft::UI::Composition::SystemBackdrops::DesktopAcrylicController acrylic_{nullptr};
    winrt::Microsoft::UI::Composition::SystemBackdrops::SystemBackdropConfiguration acrylic_config_{nullptr};
    bool has_backdrop_ = false;
    bool visible_ = false;
    bool hiding_ = false;

    std::shared_ptr<spot::ui::LauncherViewModel> view_model_;
    winrt::com_ptr<IconProvider> icons_;
    std::unordered_map<std::uint64_t, ResultTile> tiles_;
    std::vector<ResultTile> spare_tiles_;
    std::vector<spot::ui::LauncherItem> rendered_items_;
    std::vector<std::size_t> row_starts_;
    std::optional<std::size_t> selected_index_;
    bool results_current_ = false;
    bool navigating_results_ = false;
    bool search_busy_ = false;
    bool ai_search_busy_ = false;
    const wchar_t* search_state_key_ = L"Launcher.EmptyState";
};

} // namespace SpotSearching
