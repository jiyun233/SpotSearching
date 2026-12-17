#include "shell_common.h"

#include "LauncherWindow.h"

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cwctype>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <unordered_set>

#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Composition.SystemBackdrops.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.ViewManagement.h>

#include "app_services.h"
#include "spot/common/log.h"
#include "spot/platform/file_preview.h"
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
constexpr std::size_t kResultColumns = 6;
constexpr std::size_t kWarmTileCount = 20;
constexpr std::array kSectionLabels{L"Launcher.Category.Apps", L"Launcher.Category.Files", L"Launcher.Category.Folders",
                                    L"Launcher.Category.Other"};

std::size_t ResultSectionIndex(spot_item_kind kind) {
    switch (kind) {
    case SPOT_ITEM_APP:
        return 0;
    case SPOT_ITEM_FILE:
        return 1;
    case SPOT_ITEM_FOLDER:
        return 2;
    default:
        return 3;
    }
}

/* 无边框窗口只能靠窗口区域做圆角，半径与 XAML 里的视觉圆角保持一致。 */
constexpr int kWindowCornerRadius = 14;

/* 小幅位移与缩放，避免文字明显伸缩；退场比入场更快。 */
constexpr int kEnterMillis = 160;
constexpr int kExitMillis = 90;
constexpr double kEnterScale = 0.985;
constexpr double kEnterOffset = 6.0;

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
    search_progress_ = FindNamed<ProgressRing>(root_, L"SearchProgress");
    results_scroll_ = FindNamed<ScrollViewer>(root_, L"ResultsScroll");
    empty_state_ = FindNamed<StackPanel>(root_, L"EmptyState");
    empty_state_text_ = FindNamed<TextBlock>(root_, L"EmptyStateText");
    footer_hint_ = FindNamed<TextBlock>(root_, L"FooterHint");

    preview_panel_ = FindNamed<Grid>(root_, L"FilePreview");
    preview_title_ = FindNamed<TextBlock>(root_, L"PreviewTitle");
    preview_status_ = FindNamed<TextBlock>(root_, L"PreviewStatus");
    preview_text_ = FindNamed<TextBlock>(root_, L"PreviewText");
    preview_scroll_ = FindNamed<ScrollViewer>(root_, L"PreviewScroll");
    preview_image_ = FindNamed<Image>(root_, L"PreviewImage");
    preview_button_ = FindNamed<Button>(root_, L"PreviewButton");

    ApplyChrome();
    ApplyLocalizedText();
    BuildResultSections();
    BindEvents();
    BuildMotion();
    ApplyTheme(AppServices::Instance().theme());

    const auto& services = AppServices::Instance();
    view_model_ = services.launcher();

    auto dispatcher = window_.DispatcherQueue();
    icons_ = winrt::make_self<IconProvider>(dispatcher);
    auto weak_self = get_weak();
    auto queued = std::make_shared<std::atomic<bool>>(false);
    std::weak_ptr<spot::ui::LauncherViewModel> weak_model = view_model_;
    view_model_->SetUpdateHandler(
        [dispatcher, weak_self, weak_model, queued](std::vector<spot::ui::LauncherItem> const&, bool) {
            if (queued->exchange(true)) {
                return;
            }
            /* 一次只排一个刷新，执行时读取最新快照，输入事件优先于结果绘制。 */
            if (!dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low,
                                       [weak_self, weak_model, queued] {
                                           queued->store(false);
                                           if (const auto self = weak_self.get()) {
                                               if (const auto model = weak_model.lock()) {
                                                   self->UpdateSearchProgress();
                                                   self->RenderItems(model->Snapshot());
                                               }
                                           }
                                       })) {
                queued->store(false);
            }
        });
    dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak_self] {
        if (const auto self = weak_self.get()) {
            self->WarmResultTiles();
        }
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
    empty_state_text_.Text(hstring{strings.Get(search_state_key_)});
    Automation::AutomationProperties::SetName(search_progress_, strings.Get(L"Launcher.SearchProgress"));
    footer_hint_.Text(hstring{strings.Get(L"Launcher.Hint")});
    footer_hint_.Visibility(rendered_items_.empty() ? Visibility::Collapsed : Visibility::Visible);
    Automation::AutomationProperties::SetName(query_box_, query_box_.PlaceholderText());
    for (std::size_t i = 0; i < sections_.size(); ++i) {
        if (sections_[i].title) {
            sections_[i].title.Text(hstring{strings.Get(kSectionLabels[i])});
        }
    }
    preview_status_.Text(hstring{strings.Get(preview_status_key_)});
    UpdatePreviewButton();
}

void LauncherWindow::ApplyTheme(ThemeChoice choice) {
    ApplyThemeToElement(root_, choice);

    const bool contrast = HighContrastEnabled();
    if (auto panel = root_.try_as<Panel>()) {
        panel.Background(SolidColorBrush{contrast        ? SystemColor(COLOR_WINDOW)
                                         : has_backdrop_ ? winrt::Windows::UI::Color{}
                                                         : FallbackSurfaceColor(choice)});
    }
    if (!MotionEnabled()) {
        StopPanelAnimation();
        if (hiding_) {
            ActuallyHide();
        } else if (visible_) {
            PlayEntranceAnimation();
        }
    }
    for (std::size_t i = 0; i < rendered_items_.size(); ++i) {
        AnimateTile(tiles_.at(rendered_items_[i].id), selected_index_ == i, false);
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
    query_box_.PreviewKeyDown({this, &LauncherWindow::OnQueryKeyDown});
    query_box_.GotFocus({this, &LauncherWindow::OnQueryGotFocus});
    query_box_.LostFocus({this, &LauncherWindow::OnQueryLostFocus});
    window_.Activated({this, &LauncherWindow::OnActivated});
    preview_button_.Click([weak = get_weak()](auto&&, auto&&) {
        if (auto self = weak.get()) {
            self->TogglePreview();
            self->query_box_.Focus(FocusState::Programmatic);
        }
    });
}

void LauncherWindow::BuildMotion() {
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
    if (!MotionEnabled()) {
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
    if (!MotionEnabled()) {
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
    SetSearchProgress(false, false);

    /* 退场完成后再清空，避免先闪成空面板；隐藏期间的异步批次也不会重新填入列表。 */
    ClosePreview(false);
    query_box_.Text(L"");
    if (view_model_) {
        view_model_->Reset();
    }
    SelectResult(std::nullopt);
    for (auto& section : sections_) {
        section.grid.Children().Clear();
        section.container.Visibility(Visibility::Collapsed);
    }
    for (auto& entry : tiles_) {
        spare_tiles_.push_back(std::move(entry.second));
    }
    tiles_.clear();
    rendered_items_.clear();
    row_starts_.clear();
    results_current_ = false;
    navigating_results_ = false;
    results_scroll_.ChangeView(nullptr, 0.0, nullptr, true);
    results_scroll_.Visibility(Visibility::Collapsed);
    icons_->Update({});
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
    icons_->Update({});
    root_.IsHitTestVisible(false);
    /* 保持退场期间的亚克力着色与内容，真正隐藏后再失活与复位。 */
    PlayHideAnimation();
}

void LauncherWindow::Shutdown() {
    StopPanelAnimation();
    visible_ = false;
    hiding_ = false;
    if (view_model_) {
        view_model_->SetUpdateHandler(nullptr);
        view_model_->Reset();
        view_model_.reset();
    }
    icons_ = nullptr;
}

void LauncherWindow::SetSearchProgress(bool busy, bool ai) {
    if (search_busy_ == busy && ai_search_busy_ == ai) {
        return;
    }
    search_busy_ = busy;
    ai_search_busy_ = ai;
    search_state_key_ = !busy ? L"Launcher.EmptyState" : (ai ? L"Launcher.AiSearching" : L"Launcher.WebSearching");
    search_progress_.IsActive(busy);
    search_progress_.Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
    const auto& strings = AppServices::Instance().strings();
    empty_state_text_.Text(hstring{strings.Get(search_state_key_)});
}

void LauncherWindow::UpdateSearchProgress() {
    if (!view_model_) {
        SetSearchProgress(false, false);
        return;
    }
    const auto text = query_box_.Text();
    const std::wstring_view query{text.c_str(), text.size()};
    const bool ai = IsAiQuery(query);
    const bool web = WebSearchEnabled() && !spot::services::IsLocalCommandQuery(spot::platform::ToUtf8(query));
    SetSearchProgress(view_model_->searching() && (ai || web), ai);
}

bool LauncherWindow::WebSearchEnabled() const {
    const auto* web = AppServices::Instance().web_search();
    return web != nullptr && web->enabled();
}

bool LauncherWindow::IsAiQuery(std::wstring_view query) const {
    const auto* semantic = AppServices::Instance().semantic();
    if (semantic == nullptr || !semantic->enabled()) {
        return false;
    }
    const auto space = [](wchar_t ch) { return std::iswspace(static_cast<wint_t>(ch)) != 0 || ch == L'\u3000'; };
    while (!query.empty() && space(query.front())) {
        query.remove_prefix(1);
    }
    if (query.size() < 2 || (query.front() != L'?' && query.front() != L'？')) {
        return false;
    }
    query.remove_prefix(1);
    return std::any_of(query.begin(), query.end(), [space](wchar_t ch) { return !space(ch); });
}

void LauncherWindow::AnimateFocusGlow(bool focused) {
    if (!query_glow_) {
        return;
    }
    if (!MotionEnabled()) {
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
    if (!MotionEnabled()) {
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

void LauncherWindow::BuildResultSections() {
    auto const resources = root_.Resources();
    result_tile_template_ = resources.Lookup(box_value(L"ResultTileTemplate")).as<DataTemplate>();
    auto const section_template = resources.Lookup(box_value(L"ResultSectionTemplate")).as<DataTemplate>();
    auto const host = FindNamed<StackPanel>(root_, L"ResultSections");
    auto const& strings = AppServices::Instance().strings();
    for (std::size_t i = 0; i < sections_.size(); ++i) {
        auto& section = sections_[i];
        section.container = section_template.LoadContent().as<FrameworkElement>();
        section.title = FindNamed<TextBlock>(section.container, L"SectionTitle");
        auto const& title = section.title;
        title.Text(hstring{strings.Get(kSectionLabels[i])});
        Automation::AutomationProperties::SetHeadingLevel(title, Automation::Peers::AutomationHeadingLevel::Level1);
        section.grid = FindNamed<Grid>(section.container, L"SectionGrid");
        section.divider = FindNamed<Border>(section.container, L"SectionDivider");
        section.container.Visibility(Visibility::Collapsed);
        for (std::size_t column = 0; column < kResultColumns; ++column) {
            ColumnDefinition definition;
            definition.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
            section.grid.ColumnDefinitions().Append(definition);
        }
        host.Children().Append(section.container);
    }
}

LauncherWindow::ResultTile LauncherWindow::CreateResultTile() {
    ResultTile tile;
    tile.button = result_tile_template_.LoadContent().as<Button>();
    tile.icon = FindNamed<Image>(tile.button, L"TileIcon");
    tile.title = FindNamed<TextBlock>(tile.button, L"TileTitle");
    tile.subtitle = FindNamed<TextBlock>(tile.button, L"TileSubtitle");
    tile.badge = FindNamed<TextBlock>(tile.button, L"TileBadge");
    tile.highlight = FindNamed<Border>(tile.button, L"TileHighlight");
    tile.button.Click({this, &LauncherWindow::OnResultClicked});
    tile.button.DoubleTapped({this, &LauncherWindow::OnResultDoubleTapped});
    return tile;
}

void LauncherWindow::WarmResultTiles() {
    if (visible_ || !view_model_) {
        return;
    }
    const auto limit = std::min(kWarmTileCount, AppServices::Instance().coordinator().max_results());
    if (spare_tiles_.size() >= limit) {
        return;
    }
    spare_tiles_.push_back(CreateResultTile());
    auto weak_self = get_weak();
    window_.DispatcherQueue().TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak_self] {
        if (const auto self = weak_self.get()) {
            self->WarmResultTiles();
        }
    });
}

void LauncherWindow::DetachTile(ResultTile const& tile) {
    auto const children = sections_[tile.section].grid.Children();
    std::uint32_t position = 0;
    if (children.IndexOf(tile.button, position)) {
        children.RemoveAt(position);
    }
}

void LauncherWindow::RenderItems(std::vector<spot::ui::LauncherItem> const& items) {
    // Keep the preview and its selection stable while the same query receives new batches.
    if (!preview_target_.empty()) {
        preview_results_changed_ = true;
        return;
    }
    if (!visible_) {
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    std::array<std::vector<std::reference_wrapper<spot::ui::LauncherItem const>>, kSectionLabels.size()> grouped;
    std::unordered_set<std::uint64_t> wanted;
    for (auto const& item : items) {
        grouped[ResultSectionIndex(item.kind)].push_back(std::cref(item));
        wanted.insert(item.id);
    }
    /* Result IDs keep their controls and selection through progressive batches. */
    const auto previous = selected_index_ ? std::optional{rendered_items_[*selected_index_].id} : std::nullopt;
    if (previous && !wanted.contains(*previous)) {
        SelectResult(std::nullopt);
    }
    for (auto it = tiles_.begin(); it != tiles_.end();) {
        if (wanted.contains(it->first)) {
            ++it;
            continue;
        }
        DetachTile(it->second);
        spare_tiles_.push_back(std::move(it->second));
        it = tiles_.erase(it);
    }

    rendered_items_.clear();
    rendered_items_.reserve(items.size());
    row_starts_.clear();
    std::vector<IconProvider::Request> icons;
    icons.reserve(items.size());
    std::optional<std::size_t> retained;
    for (std::size_t section_index = 0; section_index < sections_.size(); ++section_index) {
        auto const& section = sections_[section_index];
        auto const& group = grouped[section_index];
        section.container.Visibility(group.empty() ? Visibility::Collapsed : Visibility::Visible);
        section.divider.Visibility(rendered_items_.empty() ? Visibility::Collapsed : Visibility::Visible);
        auto const rows = section.grid.RowDefinitions();
        const auto row_count = (group.size() + kResultColumns - 1) / kResultColumns;
        while (rows.Size() < row_count) {
            RowDefinition definition;
            definition.Height(GridLengthHelper::Auto());
            rows.Append(definition);
        }
        while (rows.Size() > row_count) {
            rows.RemoveAtEnd();
        }
        for (std::size_t position = 0; position < group.size(); ++position) {
            auto const& item = group[position].get();
            const std::size_t index = rendered_items_.size();
            if (position % kResultColumns == 0) {
                row_starts_.push_back(index);
            }
            auto it = tiles_.find(item.id);
            if (it == tiles_.end()) {
                if (spare_tiles_.empty()) {
                    spare_tiles_.push_back(CreateResultTile());
                }
                it = tiles_.emplace(item.id, std::move(spare_tiles_.back())).first;
                spare_tiles_.pop_back();
                AnimateTile(it->second, false, false);
                section.grid.Children().Append(it->second.button);
            } else if (it->second.section != section_index) {
                DetachTile(it->second);
                section.grid.Children().Append(it->second.button);
            }
            auto& tile = it->second;
            tile.section = section_index;
            tile.button.Tag(box_value(static_cast<std::uint32_t>(index)));
            const hstring title{item.title};
            tile.title.Text(title);
            const hstring subtitle{item.subtitle};
            tile.subtitle.Text(subtitle);
            tile.subtitle.Visibility(subtitle.empty() ? Visibility::Collapsed : Visibility::Visible);
            const hstring badge{item.badge};
            tile.badge.Text(badge);
            tile.badge.Visibility(badge.empty() ? Visibility::Collapsed : Visibility::Visible);
            Automation::AutomationProperties::SetName(tile.button, title);
            ToolTipService::SetToolTip(tile.button, box_value(item.target.empty() ? title : hstring{item.target}));
            Grid::SetColumn(tile.button, static_cast<int>(position % kResultColumns));
            Grid::SetRow(tile.button, static_cast<int>(position / kResultColumns));
            icons.push_back({item.target, tile.icon});
            rendered_items_.push_back(item);
            if (item.id == previous) {
                retained = index;
            }
        }
    }
    row_starts_.push_back(rendered_items_.size());
    results_current_ = true;
    const bool has_results = !items.empty();
    results_scroll_.Visibility(has_results ? Visibility::Visible : Visibility::Collapsed);
    selected_index_ = retained;
    SelectResult(has_results ? std::optional{navigating_results_ && retained ? *retained : std::size_t{0}}
                             : std::nullopt);
    icons_->Update(icons);
    results_separator_.Visibility(has_results ? Visibility::Visible : Visibility::Collapsed);
    footer_hint_.Visibility(has_results ? Visibility::Visible : Visibility::Collapsed);

    const bool show_empty = !has_results && !query_box_.Text().empty();
    const bool was_empty_visible = empty_state_.Visibility() == Visibility::Visible;
    empty_state_.Visibility(show_empty ? Visibility::Visible : Visibility::Collapsed);
    if (show_empty && !was_empty_visible) {
        AnimateEmptyState();
    }
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started);
    SPOT_LOG_DEBUG("result render: %zu tiles, %lld us", items.size(), static_cast<long long>(elapsed.count()));
}

void LauncherWindow::AnimateTile(ResultTile& tile, bool selected, bool animate) {
    constexpr double kSelectedOpacity = 0.27;
    const double opacity = tile.highlight.Opacity();
    if (tile.motion) {
        tile.motion.Stop();
        tile.motion = nullptr;
    }
    const bool contrast = HighContrastEnabled();
    if (contrast) {
        tile.highlight.BorderBrush(SolidColorBrush{SystemColor(COLOR_WINDOWTEXT)});
        tile.highlight.BorderThickness(Thickness{2, 2, 2, 2});
    } else {
        tile.highlight.BorderThickness(Thickness{});
    }
    const double target = selected ? (contrast ? 1.0 : kSelectedOpacity) : 0.0;
    tile.highlight.Opacity(target);
    if (!animate || opacity == target) {
        return;
    }
    /* 从当前透明度接续，快速反向切换时无需先跳回起点。 */
    DoubleAnimation fade;
    fade.From(opacity);
    fade.To(target);
    fade.Duration(Milliseconds(selected ? 150 : 115));
    fade.EasingFunction(EaseOut());
    fade.FillBehavior(FillBehavior::Stop);
    Storyboard::SetTarget(fade, tile.highlight);
    Storyboard::SetTargetProperty(fade, L"Opacity");
    tile.motion = Storyboard{};
    tile.motion.Children().Append(fade);
    tile.motion.Begin();
}

void LauncherWindow::SelectResult(std::optional<std::size_t> index, bool scroll) {
    if (selected_index_ != index) {
        const bool animate = visible_ && MotionEnabled();
        if (selected_index_) {
            AnimateTile(tiles_.at(rendered_items_[*selected_index_].id), false, animate);
        }
        selected_index_ = index;
        if (selected_index_) {
            AnimateTile(tiles_.at(rendered_items_[*selected_index_].id), true, animate);
        }
    }
    UpdatePreviewButton();
    if (scroll && selected_index_) {
        tiles_.at(rendered_items_[*selected_index_].id).button.StartBringIntoView();
    }
}

void LauncherWindow::MoveGridSelection(winrt::Windows::System::VirtualKey key) {
    if (!results_current_ || !selected_index_) {
        return;
    }
    using winrt::Windows::System::VirtualKey;
    const auto index = *selected_index_;
    const auto next_row = std::upper_bound(row_starts_.begin(), row_starts_.end(), index);
    const auto row = next_row - 1;
    const auto column = index - *row;
    navigating_results_ = true;
    switch (key) {
    case VirtualKey::Left:
        if (index > *row) {
            SelectResult(index - 1, true);
        }
        break;
    case VirtualKey::Right:
        if (index + 1 < *next_row) {
            SelectResult(index + 1, true);
        }
        break;
    case VirtualKey::Up:
        if (row != row_starts_.begin()) {
            SelectResult(std::min(*(row - 1) + column, *row - 1), true);
        } else {
            navigating_results_ = false;
        }
        break;
    case VirtualKey::Down:
        if (next_row + 1 != row_starts_.end()) {
            SelectResult(std::min(*next_row + column, *(next_row + 1) - 1), true);
        }
        break;
    default:
        break;
    }
}

std::optional<std::size_t> LauncherWindow::ResultIndex(IInspectable const& sender) const {
    const auto index = unbox_value<std::uint32_t>(sender.as<Button>().Tag());
    return results_current_ && index < rendered_items_.size() ? std::optional<std::size_t>{index} : std::nullopt;
}

void LauncherWindow::OnQueryTextChanged(IInspectable const&, TextChangedEventArgs const&) {
    if (!view_model_ || !visible_) {
        return;
    }
    ClosePreview(false);
    const auto started = std::chrono::steady_clock::now();
    auto const text = query_box_.Text();
    /* 立即丢弃过期图标排队项；新批次到来后再绑定当前结果。 */
    icons_->Update({});
    SelectResult(std::nullopt);
    results_current_ = false;
    navigating_results_ = false;
    results_scroll_.ChangeView(nullptr, 0.0, nullptr, true);
    const std::wstring_view query{text.c_str(), text.size()};
    view_model_->OnQueryChanged(query);
    UpdateSearchProgress();
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started);
    SPOT_LOG_DEBUG("query submit: %lld us", static_cast<long long>(elapsed.count()));
}

void LauncherWindow::OnQueryKeyDown(IInspectable const&, Input::KeyRoutedEventArgs const& args) {
    if (!view_model_) {
        return;
    }

    using winrt::Windows::System::VirtualKey;
    if (args.Key() == VirtualKey::F3) {
        args.Handled(true);
        TogglePreview();
        return;
    }
    if (args.Key() == VirtualKey::Escape && !preview_target_.empty()) {
        args.Handled(true);
        ClosePreview();
        return;
    }

    switch (const auto key = args.Key()) {
    case VirtualKey::Enter:
        InvokeSelection(selected_index_);
        args.Handled(true);
        break;
    case VirtualKey::Left:
    case VirtualKey::Right:
        if (!navigating_results_) {
            break;
        }
        [[fallthrough]];
    case VirtualKey::Up:
    case VirtualKey::Down:
        if (preview_target_.empty() && results_current_ && selected_index_) {
            MoveGridSelection(key);
            args.Handled(true);
        }
        break;
    case VirtualKey::Escape:
        Hide();
        args.Handled(true);
        break;
    default:
        break;
    }
}

void LauncherWindow::UpdatePreviewButton() {
    const bool open = !preview_target_.empty();
    const bool file_selected = selected_index_ && *selected_index_ < rendered_items_.size() &&
                               rendered_items_[*selected_index_].kind == SPOT_ITEM_FILE;
    preview_button_.Visibility(open || file_selected ? Visibility::Visible : Visibility::Collapsed);
    if (open || file_selected) {
        const auto& strings = AppServices::Instance().strings();
        preview_button_.Content(box_value(strings.Get(open ? L"Launcher.Preview.Close" : L"Launcher.Preview.Open")));
    }
}

void LauncherWindow::ClosePreview(bool refresh_results) {
    if (preview_target_.empty()) {
        return;
    }
    preview_target_.clear();
    preview_image_.Source(nullptr);
    preview_text_.Text(L"");
    preview_panel_.Visibility(Visibility::Collapsed);
    if (std::exchange(preview_results_changed_, false) && refresh_results && view_model_) {
        RenderItems(view_model_->Snapshot());
    } else {
        results_scroll_.Visibility(rendered_items_.empty() ? Visibility::Collapsed : Visibility::Visible);
        UpdatePreviewButton();
    }
}

void LauncherWindow::TogglePreview() {
    if (!preview_target_.empty()) {
        ClosePreview();
        return;
    }
    if (!results_current_ || !selected_index_ || rendered_items_[*selected_index_].kind != SPOT_ITEM_FILE) {
        return;
    }
    const auto& item = rendered_items_[*selected_index_];
    preview_target_ = item.target;
    preview_title_.Text(hstring{item.title});
    preview_status_key_ = L"Launcher.Preview.Loading";
    preview_status_.Text(hstring{AppServices::Instance().strings().Get(preview_status_key_)});
    results_scroll_.Visibility(Visibility::Collapsed);
    preview_panel_.Visibility(Visibility::Visible);
    preview_image_.Visibility(Visibility::Collapsed);
    preview_scroll_.Visibility(Visibility::Visible);
    preview_scroll_.ChangeView(nullptr, 0.0, nullptr, true);
    UpdatePreviewButton();
    if (!preview_loading_) {
        LoadPreview();
    }
}

winrt::fire_and_forget LauncherWindow::LoadPreview() {
    using namespace Windows::Graphics::Imaging;
    using namespace Windows::Storage::Streams;
    using spot::platform::PreviewStatus;
    auto lifetime = get_strong();
    const auto target = preview_target_;
    const apartment_context ui;
    preview_loading_ = true;
    spot::platform::FilePreview result{PreviewStatus::Unavailable};
    InMemoryRandomAccessStream stream{nullptr};
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    co_await resume_background();
    try {
        result = spot::platform::ReadFilePreview(target);
        if (result.status == PreviewStatus::Image) {
            stream = InMemoryRandomAccessStream{};
            DataWriter writer{stream};
            writer.WriteBytes(result.image);
            co_await writer.StoreAsync();
            writer.DetachStream();
            stream.Seek(0);
            auto decoder = co_await BitmapDecoder::CreateAsync(stream);
            width = decoder.PixelWidth();
            height = decoder.PixelHeight();
            if (width > 16000 || height > 16000 || static_cast<std::uint64_t>(width) * height > 48'000'000) {
                result.status = PreviewStatus::TooLarge;
            }
        }
    } catch (...) {
        result.status = PreviewStatus::Unavailable;
    }
    co_await ui;
    Media::Imaging::BitmapImage bitmap{nullptr};
    if (visible_ && preview_target_ == target && result.status == PreviewStatus::Image) {
        try {
            stream.Seek(0);
            bitmap = Media::Imaging::BitmapImage{};
            if (width >= height) {
                bitmap.DecodePixelWidth(static_cast<int>(std::min(width, 1024u)));
            } else {
                bitmap.DecodePixelHeight(static_cast<int>(std::min(height, 1024u)));
            }
            co_await bitmap.SetSourceAsync(stream);
        } catch (const hresult_error&) {
            result.status = PreviewStatus::Unavailable;
        }
    }
    preview_loading_ = false;
    if (!visible_ || preview_target_.empty()) {
        co_return;
    }
    if (preview_target_ != target) {
        LoadPreview();
        co_return;
    }
    switch (result.status) {
    case PreviewStatus::Text:
        preview_text_.Text(hstring{result.text});
        preview_status_key_ =
            result.truncated ? L"Launcher.Preview.Truncated" : (result.text.empty() ? L"Launcher.Preview.Empty" : L"");
        break;
    case PreviewStatus::Image:
        preview_image_.Source(bitmap);
        preview_image_.Visibility(Visibility::Visible);
        preview_scroll_.Visibility(Visibility::Collapsed);
        preview_status_key_ = L"";
        break;
    case PreviewStatus::Unsupported:
        preview_status_key_ = L"Launcher.Preview.Unsupported";
        break;
    case PreviewStatus::Unavailable:
        preview_status_key_ = L"Launcher.Preview.Unavailable";
        break;
    case PreviewStatus::TooLarge:
        preview_status_key_ = L"Launcher.Preview.TooLarge";
        break;
    }
    preview_status_.Text(hstring{AppServices::Instance().strings().Get(preview_status_key_)});
}

void LauncherWindow::OnResultClicked(IInspectable const& sender, RoutedEventArgs const&) {
    if (const auto index = ResultIndex(sender)) {
        navigating_results_ = true;
        SelectResult(index);
    }
}

void LauncherWindow::OnResultDoubleTapped(IInspectable const& sender, Input::DoubleTappedRoutedEventArgs const& args) {
    InvokeSelection(ResultIndex(sender));
    args.Handled(true);
}

void LauncherWindow::OnActivated(IInspectable const&, WindowActivatedEventArgs const& args) {
    if (args.WindowActivationState() == WindowActivationState::Deactivated) {
        /* 失焦即收起，和 Spotlight 一致。 */
        Hide();
        return;
    }
    query_box_.Focus(FocusState::Programmatic);
}

void LauncherWindow::InvokeSelection(std::optional<std::size_t> index) {
    if (!view_model_ || !results_current_ || !index || *index >= rendered_items_.size()) {
        return;
    }
    auto const& item = rendered_items_[*index];
    if (item.target.empty()) {
        return;
    }

    const bool opened = item.kind == SPOT_ITEM_WEB ? spot::platform::OpenUrl(spot::platform::ToUtf8(item.target))
                                                   : spot::platform::OpenWithShell(std::filesystem::path{item.target});
    if (!opened) {
        const std::string target_utf8 = spot::platform::ToUtf8(item.target);
        SPOT_LOG_WARN("无法打开目标：%s", target_utf8.c_str());
        return;
    }

    auto const query = query_box_.Text();
    ::SpotSearching::AppServices::Instance().RecordInvocation(std::wstring_view{query.c_str(), query.size()}, item);
    Hide();
}

} // namespace SpotSearching
