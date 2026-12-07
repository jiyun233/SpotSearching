#include "shell_common.h"

#include "LauncherWindow.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <utility>

#include <winrt/Microsoft.UI.Xaml.Media.h>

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

/* XAML 的 Duration 不是 TimeSpan：必须经 DurationHelper 构造。 */
Duration Milliseconds(int value) {
    return DurationHelper::FromTimeSpan(winrt::Windows::Foundation::TimeSpan{std::chrono::milliseconds{value}});
}

} // namespace

LauncherWindow::LauncherWindow() {
    root_ = LoadXamlLayout(L"LauncherWindow.xaml");

    window_ = Window{};
    window_.Title(L"SpotSearching");
    window_.Content(root_);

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

    /* 无边框窗口拿不到 DWM 圆角，改用窗口区域裁剪，保证亚克力面板也是圆角。 */
    ApplyRoundedWindowRegion(handle, kWindowCornerRadius);
    has_backdrop_ = TryApplyBackdrop(window_, /*acrylic=*/true);

    /* 水平居中、约在屏幕上方 1/4 处，接近 Spotlight 的位置。 */
    const auto area = winrt::Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(
        app_window.Id(), winrt::Microsoft::UI::Windowing::DisplayAreaFallback::Primary);
    if (area) {
        const auto work = area.WorkArea();
        app_window.Move({work.X + (work.Width - width) / 2, work.Y + work.Height / 4});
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
}

void LauncherWindow::BindEvents() {
    query_box_.TextChanged({this, &LauncherWindow::OnQueryTextChanged});
    query_box_.KeyDown({this, &LauncherWindow::OnQueryKeyDown});
    results_list_.ItemClick({this, &LauncherWindow::OnResultClicked});
    window_.Activated({this, &LauncherWindow::OnActivated});
}

void LauncherWindow::BuildMotion() {
    /* 结果增删用 WinUI 主题过渡：新条目淡入、旧条目淡出，不需要手写计时器。 */
    TransitionCollection transitions;
    transitions.Append(AddDeleteThemeTransition{});
    results_list_.ItemContainerTransitions(transitions);

    /* 面板出现：整体淡入 + 轻微上浮，和 Spotlight 的"浮出"观感一致。 */
    auto offset = TranslateTransform{};
    root_.RenderTransform(offset);

    CubicEase ease;
    ease.EasingMode(EasingMode::EaseOut);

    DoubleAnimation fade;
    fade.From(0.0);
    fade.To(1.0);
    fade.Duration(Milliseconds(200));
    Storyboard::SetTarget(fade, root_);
    Storyboard::SetTargetProperty(fade, L"Opacity");

    DoubleAnimation rise;
    rise.From(12.0);
    rise.To(0.0);
    rise.Duration(Milliseconds(220));
    rise.EasingFunction(ease);
    Storyboard::SetTarget(rise, offset);
    Storyboard::SetTargetProperty(rise, L"Y");

    entrance_storyboard_ = Storyboard{};
    entrance_storyboard_.Children().Append(fade);
    entrance_storyboard_.Children().Append(rise);
}

void LauncherWindow::PlayEntranceAnimation() {
    if (!entrance_storyboard_) {
        return;
    }
    entrance_storyboard_.Stop();
    entrance_storyboard_.Begin();
}

void LauncherWindow::Show() {
    window_.AppWindow().Show();
    window_.Activate();
    /* 快捷键触发是异步的，Activate 往往抢不到前台，需要显式强制一次。 */
    ForceForeground(WindowHandleOf(window_));
    query_box_.Focus(FocusState::Programmatic);
    query_box_.SelectAll();
    PlayEntranceAnimation();
}

void LauncherWindow::Hide() {
    query_box_.Text(L"");
    if (view_model_) {
        view_model_->Reset();
    }
    results_list_.Items().Clear();
    empty_state_.Visibility(Visibility::Collapsed);
    footer_hint_.Visibility(Visibility::Collapsed);
    window_.AppWindow().Hide();
}

void LauncherWindow::RenderItems(std::vector<spot::ui::LauncherItem> const& items) {
    auto list = results_list_;
    list.Items().Clear();

    for (auto const& item : items) {
        StackPanel panel;
        panel.Spacing(2);
        panel.VerticalAlignment(VerticalAlignment::Center);

        TextBlock title;
        title.Text(hstring{item.title});
        title.FontSize(15);
        title.TextTrimming(TextTrimming::CharacterEllipsis);

        std::wstring meta = item.subtitle;
        if (!item.badge.empty()) {
            if (!meta.empty()) {
                meta += L"  ·  ";
            }
            meta += item.badge;
        }

        TextBlock subtitle;
        subtitle.Text(hstring{meta});
        subtitle.FontSize(12);
        subtitle.Opacity(0.6);
        subtitle.TextTrimming(TextTrimming::CharacterEllipsis);

        panel.Children().Append(title);
        panel.Children().Append(subtitle);

        Image icon;
        icon.Width(32);
        icon.Height(32);
        icon.Source(icons_.Get(item.target));

        StackPanel row_content;
        row_content.Orientation(Orientation::Horizontal);
        row_content.Spacing(12);
        row_content.VerticalAlignment(VerticalAlignment::Center);
        row_content.Children().Append(icon);
        row_content.Children().Append(panel);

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

    /* 空状态只在用户输入过内容时提示，空面板保持干净（Spotlight 的样子）。 */
    const bool has_query = query_box_.Text().size() > 0;
    empty_state_.Visibility(items.empty() && has_query ? Visibility::Visible : Visibility::Collapsed);
    footer_hint_.Visibility(items.empty() ? Visibility::Collapsed : Visibility::Visible);
}

void LauncherWindow::OnQueryTextChanged(IInspectable const&, TextChangedEventArgs const&) {
    if (!view_model_) {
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
