#include "shell_common.h"

#include "LauncherWindow.h"

#include <filesystem>
#include <string>
#include <utility>

#include "app_services.h"
#include "spot/common/log.h"
#include "spot/platform/shell.h"
#include "spot/platform/utf.h"
#include "window_utils.h"
#include "xaml_loader.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace SpotSearching {
namespace {

constexpr int kWindowWidth = 680;
constexpr int kWindowHeight = 420;

} // namespace

LauncherWindow::LauncherWindow() {
    root_ = LoadXamlLayout(L"LauncherWindow.xaml");

    window_ = Window{};
    window_.Title(L"SpotSearching");
    window_.Content(root_);

    query_box_ = FindNamed<TextBox>(root_, L"QueryBox");
    results_list_ = FindNamed<ListView>(root_, L"ResultsList");
    empty_state_ = FindNamed<TextBlock>(root_, L"EmptyState");

    ApplyChrome();
    ApplyLocalizedText();
    BindEvents();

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
    app_window.Resize({kWindowWidth, kWindowHeight});

    /* 去掉标题栏与边框：Spotlight 只有一个输入框。 */
    if (auto presenter = app_window.Presenter().try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>()) {
        presenter.SetBorderAndTitleBar(false, false);
        presenter.IsResizable(false);
        presenter.IsMaximizable(false);
        presenter.IsMinimizable(false);
    }

    /* 水平居中、约在屏幕上方 1/4 处，接近 Spotlight 的位置。 */
    const auto area = winrt::Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(
        app_window.Id(), winrt::Microsoft::UI::Windowing::DisplayAreaFallback::Primary);
    if (area) {
        const auto work = area.WorkArea();
        app_window.Move({work.X + (work.Width - kWindowWidth) / 2, work.Y + work.Height / 4});
    }
}

void LauncherWindow::ApplyLocalizedText() {
    auto const& strings = ::SpotSearching::AppServices::Instance().strings();
    query_box_.PlaceholderText(hstring{strings.Get(L"Launcher.Placeholder")});
    empty_state_.Text(hstring{strings.Get(L"Launcher.EmptyState")});
}

void LauncherWindow::BindEvents() {
    query_box_.TextChanged({this, &LauncherWindow::OnQueryTextChanged});
    query_box_.KeyDown({this, &LauncherWindow::OnQueryKeyDown});
    results_list_.ItemClick({this, &LauncherWindow::OnResultClicked});
    window_.Activated({this, &LauncherWindow::OnActivated});
}

void LauncherWindow::Show() {
    window_.AppWindow().Show();
    window_.Activate();
    /* 快捷键触发是异步的，Activate 往往抢不到前台，需要显式强制一次。 */
    ForceForeground(WindowHandleOf(window_));
    query_box_.Focus(FocusState::Programmatic);
    query_box_.SelectAll();
}

void LauncherWindow::Hide() {
    query_box_.Text(L"");
    if (view_model_) {
        view_model_->Reset();
    }
    results_list_.Items().Clear();
    empty_state_.Visibility(Visibility::Collapsed);
    window_.AppWindow().Hide();
}

void LauncherWindow::RenderItems(std::vector<spot::ui::LauncherItem> const& items) {
    auto list = results_list_;
    list.Items().Clear();

    for (auto const& item : items) {
        StackPanel panel;
        panel.Spacing(2);

        TextBlock title;
        title.Text(hstring{item.title});
        title.FontSize(16);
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
        subtitle.Opacity(0.65);
        subtitle.TextTrimming(TextTrimming::CharacterEllipsis);

        panel.Children().Append(title);
        panel.Children().Append(subtitle);

        Image icon;
        icon.Width(32);
        icon.Height(32);
        icon.Source(icons_.Get(item.target));

        StackPanel row_content;
        row_content.Orientation(Orientation::Horizontal);
        row_content.Spacing(10);
        row_content.Children().Append(icon);
        row_content.Children().Append(panel);

        ListViewItem row;
        row.Content(row_content);
        row.Tag(box_value(static_cast<int64_t>(item.id)));
        list.Items().Append(row);
    }

    if (!items.empty()) {
        list.SelectedIndex(0);
    }

    /* 空状态只在用户输入过内容时提示，空面板保持干净（Spotlight 的样子）。 */
    const bool has_query = query_box_.Text().size() > 0;
    empty_state_.Visibility(items.empty() && has_query ? Visibility::Visible : Visibility::Collapsed);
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
