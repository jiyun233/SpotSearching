#include "shell_common.h"

#include "LauncherWindow.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <utility>

#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Composition.SystemBackdrops.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.UI.ViewManagement.h>

#include "app_services.h"
#include "spot/common/log.h"
#include "spot/platform/shell.h"
#include "spot/platform/utf.h"
#include "window_utils.h"
#include "xaml_loader.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
using namespace Microsoft::UI::Xaml::Media::Animation;

namespace SpotSearching {
namespace {

constexpr int kWindowWidth = 680;
constexpr int kWindowHeight = 420;
constexpr int kItemCornerRadius = 10;
/* 无边框窗口只能靠窗口区域做圆角，半径与 XAML 里的视觉圆角保持一致。 */
constexpr int kWindowCornerRadius = 14;

/* 小幅位移与缩放，避免文字明显伸缩；退场比入场更快。 */
constexpr int kEnterMillis = 160;
constexpr int kExitMillis = 90;
constexpr double kEnterScale = 0.985;
constexpr double kEnterOffset = 6.0;

bool AnimationsEnabled() {
    return winrt::Windows::UI::ViewManagement::UISettings{}.AnimationsEnabled();
}

Duration Milliseconds(int value) {
    return DurationHelper::FromTimeSpan(winrt::Windows::Foundation::TimeSpan{std::chrono::milliseconds{value}});
}

CubicEase EaseOut() {
    CubicEase ease;
    ease.EasingMode(EasingMode::EaseOut);
    return ease;
}

} // namespace

LauncherWindow::LauncherWindow() {
    root_ = LoadXamlLayout(L"LauncherWindow.xaml");

    window_ = Window{};
    window_.Title(L"SpotSearching");
    window_.Content(root_);

    query_glow_ = FindNamed<Border>(root_, L"QueryGlow");
    results_separator_ = FindNamed<Border>(root_, L"ResultsSeparator");
    query_box_ = FindNamed<TextBox>(root_, L"QueryBox");
    results_list_ = FindNamed<ListView>(root_, L"ResultsList");
    empty_state_ = FindNamed<StackPanel>(root_, L"EmptyState");
    empty_state_text_ = FindNamed<TextBlock>(root_, L"EmptyStateText");
    footer_hint_ = FindNamed<TextBlock>(root_, L"FooterHint");

    ApplyChrome();
    ApplyLocalizedText();
    BindEvents();
    BuildMotion();
    ApplyTheme(::SpotSearching::AppServices::Instance().theme());

    auto& services = ::SpotSearching::AppServices::Instance();
    view_model_ = services.launcher();

    auto dispatcher = window_.DispatcherQueue();
    auto weak_self = get_weak();
    view_model_->SetUpdateHandler(
        [dispatcher, weak_self](std::vector<spot::ui::LauncherItem> const& items, bool is_final) {
            if (!dispatcher) {
                return;
            }
            (void)is_final;
            std::vector<spot::ui::LauncherItem> snapshot = items;
            /* 结果在 worker 线程产生，必须切回 UI 线程再碰 XAML。 */
            dispatcher.TryEnqueue([weak_self, snapshot = std::move(snapshot)]() {
                if (auto self = weak_self.get()) {
                    self->RenderItems(snapshot);
                }
            });
        });
}

void LauncherWindow::ApplyChrome() {
    auto app_window = window_.AppWindow();

    /* 尺寸按 DIP 描述，Resize/Move 用物理像素：高 DPI 下必须换算，否则内容会被裁掉。 */
    const HWND handle = WindowHandleOf(window_);
    const int width = ScaleForDpi(handle, kWindowWidth);
    const int height = ScaleForDpi(handle, kWindowHeight);
    app_window.Resize({width, height});

    /* 去掉标题栏与边框：Spotlight 只有一个输入框。 */
    if (auto presenter = app_window.Presenter().try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>()) {
        presenter.SetBorderAndTitleBar(false, false);
        presenter.IsResizable(false);
        presenter.IsMaximizable(false);
        presenter.IsMinimizable(false);
    }

    /* 优先用 Thin 亚克力（更透）；失败再退回 XAML 内置的 Base 亚克力。 */
    has_backdrop_ = TryApplyThinAcrylic();
    if (!has_backdrop_) {
        has_backdrop_ = TryApplyBackdrop(window_, /*acrylic=*/true);
    }

    /* 在 Presenter 与材质初始化后清理原生边框，再按最终窗口尺寸裁剪圆角。 */
    RemoveWindowBorder(handle);
    ApplyRoundedWindowRegion(handle, kWindowCornerRadius);

    /* 水平居中、约在屏幕上方 1/4 处，接近 Spotlight 的位置。 */
    const auto area = winrt::Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(
        app_window.Id(), winrt::Microsoft::UI::Windowing::DisplayAreaFallback::Primary);
    if (area) {
        const auto work = area.WorkArea();
        app_window.Move({work.X + (work.Width - width) / 2, work.Y + work.Height / 4});
    }
}

bool LauncherWindow::TryApplyThinAcrylic() {
    namespace backdrops = winrt::Microsoft::UI::Composition::SystemBackdrops;

    if (!backdrops::DesktopAcrylicController::IsSupported()) {
        return false;
    }

    try {
        acrylic_ = backdrops::DesktopAcrylicController{};
        acrylic_.Kind(backdrops::DesktopAcrylicKind::Thin);

        acrylic_config_ = backdrops::SystemBackdropConfiguration{};
        acrylic_config_.IsInputActive(true);
        acrylic_.SetSystemBackdropConfiguration(acrylic_config_);

        auto target = window_.as<winrt::Microsoft::UI::Composition::ICompositionSupportsSystemBackdrop>();
        if (!acrylic_.AddSystemBackdropTarget(target)) {
            acrylic_.Close();
            acrylic_ = nullptr;
            return false;
        }
        return true;
    } catch (hresult_error const& error) {
        SPOT_LOG_WARN("Thin 亚克力初始化失败（0x%08X），退回内置材质", static_cast<unsigned>(error.code().value));
        acrylic_ = nullptr;
        acrylic_config_ = nullptr;
        return false;
    }
}

void LauncherWindow::ApplyLocalizedText() {
    auto const& strings = ::SpotSearching::AppServices::Instance().strings();
    query_box_.PlaceholderText(hstring{strings.Get(L"Launcher.Placeholder")});
    empty_state_text_.Text(hstring{strings.Get(L"Launcher.EmptyState")});
    footer_hint_.Text(hstring{strings.Get(L"Launcher.Hint")});
    footer_hint_.Visibility(Visibility::Collapsed);
}

void LauncherWindow::ApplyTheme(ThemeChoice choice) {
    ApplyThemeToElement(root_, choice);

    if (!has_backdrop_) {
        if (auto panel = root_.try_as<Panel>()) {
            panel.Background(SolidColorBrush{FallbackSurfaceColor(choice)});
        }
    }

    /* 亚克力的着色要跟着主题走，否则浅色主题下背面仍是深色观察窗。 */
    if (acrylic_) {
        if (IsDarkTheme(choice)) {
            acrylic_.TintColor(winrt::Windows::UI::Color{255, 22, 22, 26});
            acrylic_.TintOpacity(0.45f);
            acrylic_.LuminosityOpacity(0.72f);
            acrylic_.FallbackColor(winrt::Windows::UI::Color{255, 26, 26, 30});
        } else {
            acrylic_.TintColor(winrt::Windows::UI::Color{255, 249, 249, 252});
            acrylic_.TintOpacity(0.55f);
            acrylic_.LuminosityOpacity(0.85f);
            acrylic_.FallbackColor(winrt::Windows::UI::Color{255, 248, 248, 250});
        }
    }
    if (acrylic_config_) {
        acrylic_config_.Theme(IsDarkTheme(choice)
                                  ? winrt::Microsoft::UI::Composition::SystemBackdrops::SystemBackdropTheme::Dark
                                  : winrt::Microsoft::UI::Composition::SystemBackdrops::SystemBackdropTheme::Light);
    }
}

void LauncherWindow::BindEvents() {
    query_box_.TextChanged({this, &LauncherWindow::OnQueryTextChanged});
    query_box_.KeyDown({this, &LauncherWindow::OnQueryKeyDown});
    query_box_.GotFocus({this, &LauncherWindow::OnQueryGotFocus});
    query_box_.LostFocus({this, &LauncherWindow::OnQueryLostFocus});
    results_list_.ItemClick({this, &LauncherWindow::OnResultClicked});
    window_.Activated({this, &LauncherWindow::OnActivated});
}

void LauncherWindow::BuildMotion() {
    /* 结果增删用 WinUI 主题过渡：新条目淡入、旧条目淡出，不需要手写计时器。 */
    TransitionCollection transitions;
    if (AnimationsEnabled()) {
        transitions.Append(AddDeleteThemeTransition{});
    }
    results_list_.ItemContainerTransitions(transitions);

    /* 锚点靠近搜索行；只设置终值，让被打断的动画能从当前画面接续。 */
    panel_transform_ = CompositeTransform{};
    root_.RenderTransform(panel_transform_);
    root_.RenderTransformOrigin({0.5f, 0.1f});

    auto const ease = EaseOut();

    DoubleAnimation fade_in;
    fade_in.To(1.0);
    fade_in.Duration(Milliseconds(110));
    fade_in.EasingFunction(ease);

    DoubleAnimation scale_x;
    scale_x.To(1.0);
    scale_x.Duration(Milliseconds(kEnterMillis));
    scale_x.EasingFunction(ease);
    Storyboard::SetTarget(scale_x, panel_transform_);
    Storyboard::SetTargetProperty(scale_x, L"ScaleX");

    DoubleAnimation scale_y;
    scale_y.To(1.0);
    scale_y.Duration(Milliseconds(kEnterMillis));
    scale_y.EasingFunction(ease);
    Storyboard::SetTarget(scale_y, panel_transform_);
    Storyboard::SetTargetProperty(scale_y, L"ScaleY");

    DoubleAnimation rise;
    rise.To(0.0);
    rise.Duration(Milliseconds(kEnterMillis));
    rise.EasingFunction(ease);
    Storyboard::SetTarget(rise, panel_transform_);
    Storyboard::SetTargetProperty(rise, L"TranslateY");

    Storyboard::SetTarget(fade_in, root_);
    Storyboard::SetTargetProperty(fade_in, L"Opacity");

    entrance_storyboard_ = Storyboard{};
    entrance_storyboard_.Children().Append(fade_in);
    entrance_storyboard_.Children().Append(scale_x);
    entrance_storyboard_.Children().Append(scale_y);
    entrance_storyboard_.Children().Append(rise);

    /* 收起：只做快速淡出 + 轻微缩回，隐藏动作由 Completed 触发。 */
    DoubleAnimation fade_out;
    fade_out.To(0.0);
    fade_out.Duration(Milliseconds(kExitMillis));
    fade_out.EasingFunction(ease);
    Storyboard::SetTarget(fade_out, root_);
    Storyboard::SetTargetProperty(fade_out, L"Opacity");

    DoubleAnimation shrink;
    shrink.To(0.995);
    shrink.Duration(Milliseconds(kExitMillis));
    shrink.EasingFunction(ease);
    Storyboard::SetTarget(shrink, panel_transform_);
    Storyboard::SetTargetProperty(shrink, L"ScaleX");

    DoubleAnimation shrink_y;
    shrink_y.To(0.995);
    shrink_y.Duration(Milliseconds(kExitMillis));
    shrink_y.EasingFunction(ease);
    Storyboard::SetTarget(shrink_y, panel_transform_);
    Storyboard::SetTargetProperty(shrink_y, L"ScaleY");

    hide_storyboard_ = Storyboard{};
    hide_storyboard_.Children().Append(fade_out);
    hide_storyboard_.Children().Append(shrink);
    hide_storyboard_.Children().Append(shrink_y);

    auto weak_self = get_weak();
    hide_storyboard_.Completed([weak_self](IInspectable const&, IInspectable const&) {
        if (auto self = weak_self.get()) {
            self->ActuallyHide();
        }
    });
}

void LauncherWindow::StopPanelAnimation() {
    /* Stop 会恢复基础值，先保存呈现值，避免反向切换时闪回完整大小/不透明。 */
    const double opacity = root_.Opacity();
    const double scale_x = panel_transform_.ScaleX();
    const double scale_y = panel_transform_.ScaleY();
    const double offset = panel_transform_.TranslateY();
    entrance_storyboard_.Stop();
    hide_storyboard_.Stop();
    root_.Opacity(opacity);
    panel_transform_.ScaleX(scale_x);
    panel_transform_.ScaleY(scale_y);
    panel_transform_.TranslateY(offset);
}

void LauncherWindow::PlayEntranceAnimation() {
    if (!AnimationsEnabled()) {
        root_.Opacity(1.0);
        panel_transform_.ScaleX(1.0);
        panel_transform_.ScaleY(1.0);
        panel_transform_.TranslateY(0.0);
        return;
    }
    entrance_storyboard_.Begin();
}

void LauncherWindow::PlayHideAnimation() {
    StopPanelAnimation();
    if (!AnimationsEnabled()) {
        ActuallyHide();
        return;
    }
    hide_storyboard_.Begin();
}

void LauncherWindow::ActuallyHide() {
    if (!window_ || !hiding_ || visible_) {
        return;
    }
    window_.AppWindow().Hide();
    hiding_ = false;
    SetVisible(false);

    /* 退场完成后再清空，避免先闪成空面板；隐藏期间的异步批次也不会重新填入列表。 */
    query_box_.Text(L"");
    if (view_model_) {
        view_model_->Reset();
    }
    results_list_.Items().Clear();
    empty_state_.Visibility(Visibility::Collapsed);
    results_separator_.Visibility(Visibility::Collapsed);
    footer_hint_.Visibility(Visibility::Collapsed);
}

void LauncherWindow::SetVisible(bool visible) {
    visible_ = visible;
    /* 让亚克力控制器知道输入是否落到本窗口（影响着色强度）。 */
    if (acrylic_config_) {
        acrylic_config_.IsInputActive(visible);
    }
}

void LauncherWindow::Show() {
    if (!visible_) {
        StopPanelAnimation();
        if (!hiding_) {
            root_.Opacity(0.0);
            panel_transform_.ScaleX(kEnterScale);
            panel_transform_.ScaleY(kEnterScale);
            panel_transform_.TranslateY(kEnterOffset);
        }
        hiding_ = false;
        SetVisible(true);
        root_.IsHitTestVisible(true);
        /* 首帧在 Show 前准备好，重复唤起已显示窗口时不重播。 */
        PlayEntranceAnimation();
    }
    window_.AppWindow().Show();
    window_.Activate();
    /* 快捷键触发是异步的，Activate 往往抢不到前台，需要显式强制一次。 */
    ForceForeground(WindowHandleOf(window_));
    query_box_.Focus(FocusState::Programmatic);
    query_box_.SelectAll();
}

void LauncherWindow::Hide() {
    if (!visible_) {
        return;
    }
    visible_ = false;
    hiding_ = true;
    root_.IsHitTestVisible(false);
    /* 保持退场期间的亚克力着色与内容，真正隐藏后再失活与复位。 */
    PlayHideAnimation();
}

void LauncherWindow::AnimateFocusGlow(bool focused) {
    if (!query_glow_) {
        return;
    }
    if (!AnimationsEnabled()) {
        query_glow_.Opacity(focused ? 0.45 : 0.0);
        return;
    }

    /* 只动画填充亮度，不画描边：Spotlight 的搜索框没有可见边框。 */
    DoubleAnimation fade;
    fade.To(focused ? 0.45 : 0.0);
    fade.Duration(Milliseconds(focused ? 160 : 240));
    fade.EasingFunction(EaseOut());
    Storyboard::SetTarget(fade, query_glow_);
    Storyboard::SetTargetProperty(fade, L"Opacity");

    Storyboard board;
    board.Children().Append(fade);
    board.Begin();
}

void LauncherWindow::AnimateEmptyState() {
    if (!empty_state_) {
        return;
    }
    if (!AnimationsEnabled()) {
        empty_state_.Opacity(1.0);
        return;
    }
    empty_state_.Opacity(0.0);

    DoubleAnimation fade;
    fade.To(1.0);
    fade.Duration(Milliseconds(160));
    fade.EasingFunction(EaseOut());
    Storyboard::SetTarget(fade, empty_state_);
    Storyboard::SetTargetProperty(fade, L"Opacity");

    Storyboard board;
    board.Children().Append(fade);
    board.Begin();
}

void LauncherWindow::OnQueryGotFocus(IInspectable const&, RoutedEventArgs const&) {
    AnimateFocusGlow(true);
}

void LauncherWindow::OnQueryLostFocus(IInspectable const&, RoutedEventArgs const&) {
    AnimateFocusGlow(false);
}

void LauncherWindow::RenderItems(std::vector<spot::ui::LauncherItem> const& items) {
    if (!visible_) {
        return;
    }
    auto list = results_list_;
    list.Items().Clear();

    for (auto const& item : items) {
        /* 行布局对齐 Spotlight：左图标、中间标题/副标题、右侧来源标签。 */
        Grid row_content;
        row_content.ColumnSpacing(12);
        row_content.VerticalAlignment(VerticalAlignment::Center);

        ColumnDefinition icon_column;
        icon_column.Width(GridLengthHelper::Auto());
        ColumnDefinition text_column;
        text_column.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
        ColumnDefinition badge_column;
        badge_column.Width(GridLengthHelper::Auto());
        row_content.ColumnDefinitions().Append(icon_column);
        row_content.ColumnDefinitions().Append(text_column);
        row_content.ColumnDefinitions().Append(badge_column);

        Image icon;
        icon.Width(32);
        icon.Height(32);
        icon.Source(icons_.Get(item.target));
        row_content.Children().Append(icon);

        StackPanel text;
        text.Spacing(2);
        text.VerticalAlignment(VerticalAlignment::Center);

        TextBlock title;
        title.Text(hstring{item.title});
        title.FontSize(15);
        title.TextTrimming(TextTrimming::CharacterEllipsis);
        text.Children().Append(title);

        if (!item.subtitle.empty()) {
            TextBlock subtitle;
            subtitle.Text(hstring{item.subtitle});
            subtitle.FontSize(12);
            subtitle.Opacity(0.6);
            subtitle.TextTrimming(TextTrimming::CharacterEllipsis);
            text.Children().Append(subtitle);
        }

        Grid::SetColumn(text, 1);
        row_content.Children().Append(text);

        if (!item.badge.empty()) {
            TextBlock badge;
            badge.Text(hstring{item.badge});
            badge.FontSize(11);
            badge.Opacity(0.45);
            badge.VerticalAlignment(VerticalAlignment::Center);
            Grid::SetColumn(badge, 2);
            row_content.Children().Append(badge);
        }

        ListViewItem row;
        row.Content(row_content);
        row.Tag(box_value(static_cast<int64_t>(item.id)));
        /* 圆角行 + 内边距：让悬停/选中高亮呈现为圆角胶囊，而不是整行直角。 */
        row.Padding({12, 8, 12, 8});
        row.Margin({0, 2, 0, 2});
        row.CornerRadius({kItemCornerRadius, kItemCornerRadius, kItemCornerRadius, kItemCornerRadius});
        row.HorizontalContentAlignment(HorizontalAlignment::Stretch);
        list.Items().Append(row);
    }

    if (!items.empty()) {
        list.SelectedIndex(0);
    }

    const bool has_results = !items.empty();
    results_separator_.Visibility(has_results ? Visibility::Visible : Visibility::Collapsed);
    footer_hint_.Visibility(has_results ? Visibility::Visible : Visibility::Collapsed);

    /* 空状态只在用户输入过内容时提示，空面板保持干净（Spotlight 的样子）。 */
    const bool has_query = query_box_.Text().size() > 0;
    const bool show_empty = !has_results && has_query;
    const bool was_empty_visible = empty_state_.Visibility() == Visibility::Visible;
    empty_state_.Visibility(show_empty ? Visibility::Visible : Visibility::Collapsed);
    if (show_empty && !was_empty_visible) {
        AnimateEmptyState();
    }
}

void LauncherWindow::OnQueryTextChanged(IInspectable const&, TextChangedEventArgs const&) {
    if (!view_model_ || !visible_) {
        return;
    }
    auto const text = query_box_.Text();
    view_model_->OnQueryChanged(std::wstring_view{text.c_str(), text.size()});
}

void LauncherWindow::OnQueryKeyDown(IInspectable const&, Input::KeyRoutedEventArgs const& args) {
    if (!view_model_) {
        return;
    }

    switch (args.Key()) {
    case winrt::Windows::System::VirtualKey::Enter:
        InvokeSelection(results_list_.SelectedIndex());
        args.Handled(true);
        break;
    case winrt::Windows::System::VirtualKey::Down:
        view_model_->MoveSelection(1);
        results_list_.SelectedIndex(view_model_->selected_index());
        args.Handled(true);
        break;
    case winrt::Windows::System::VirtualKey::Up:
        view_model_->MoveSelection(-1);
        results_list_.SelectedIndex(view_model_->selected_index());
        args.Handled(true);
        break;
    case winrt::Windows::System::VirtualKey::Escape:
        Hide();
        args.Handled(true);
        break;
    default:
        break;
    }
}

void LauncherWindow::OnResultClicked(IInspectable const&, ItemClickEventArgs const& args) {
    std::uint32_t index = 0;
    if (results_list_.Items().IndexOf(args.ClickedItem(), index)) {
        InvokeSelection(static_cast<int>(index));
    }
}

void LauncherWindow::OnActivated(IInspectable const&, WindowActivatedEventArgs const& args) {
    if (args.WindowActivationState() == WindowActivationState::Deactivated) {
        /* 失焦即收起，和 Spotlight 一致。 */
        Hide();
        return;
    }
    query_box_.Focus(FocusState::Programmatic);
}

void LauncherWindow::InvokeSelection(int index) {
    if (!view_model_ || index < 0) {
        return;
    }

    const auto snapshot = view_model_->Snapshot();
    if (static_cast<std::size_t>(index) >= snapshot.size()) {
        return;
    }

    auto const& item = snapshot[static_cast<std::size_t>(index)];
    if (item.target.empty()) {
        return;
    }

    if (!spot::platform::OpenWithShell(std::filesystem::path{item.target})) {
        const std::string target_utf8 = spot::platform::ToUtf8(item.target);
        SPOT_LOG_WARN("无法打开目标：%s", target_utf8.c_str());
        return;
    }

    auto const query = query_box_.Text();
    ::SpotSearching::AppServices::Instance().RecordInvocation(std::wstring_view{query.c_str(), query.size()}, item);
    Hide();
}

} // namespace SpotSearching
