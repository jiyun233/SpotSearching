#include "pch.h"

#include "LauncherWindow.xaml.h"

#include <filesystem>
#include <string>
#include <utility>

#include "ManagerWindow.xaml.h"
#include "app_services.h"
#include "spot/common/log.h"
#include "spot/platform/shell.h"
#include "spot/platform/utf.h"

#if __has_include("LauncherWindow.g.cpp")
#include "LauncherWindow.g.cpp"
#endif

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace winrt::SpotSearching::implementation {

LauncherWindow::LauncherWindow()
{
    InitializeComponent();
    Title(L"SpotSearching");
    AppWindow().Resize({720, 480});

    auto &services = ::SpotSearching::AppServices::Instance();
    view_model_ = services.launcher();

    auto const &strings = services.strings();
    Headline().Text(strings.Get(L"Launcher.Headline"));
    QueryBox().PlaceholderText(strings.Get(L"Launcher.Placeholder"));
    EmptyState().Text(strings.Get(L"Launcher.EmptyState"));
    ManageButton().Content(box_value(strings.Get(L"Launcher.Manage")));
    StatusText().Text(strings.Get(L"Launcher.Status.Hint"));

    auto dispatcher = DispatcherQueue();
    auto weak_window = get_weak();
    view_model_->SetUpdateHandler(
        [dispatcher, weak_window](std::vector<spot::ui::LauncherItem> const &items, bool is_final) {
            if (!dispatcher) {
                return;
            }
            std::vector<spot::ui::LauncherItem> snapshot = items;
            const bool final = is_final;
            /* 结果在 worker 线程产生，必须切回 UI 线程再碰 XAML。 */
            dispatcher.TryEnqueue([weak_window, snapshot = std::move(snapshot), final]() {
                if (auto window = weak_window.get()) {
                    window->RenderItems(snapshot);
                    if (final) {
                        window->UpdateStatus(snapshot.size());
                    }
                }
            });
        });

    QueryBox().Focus(FocusState::Programmatic);
}

void LauncherWindow::RenderItems(std::vector<spot::ui::LauncherItem> const &items)
{
    auto list = ResultsList();
    list.Items().Clear();

    for (auto const &item : items) {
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

        ListViewItem row;
        row.Content(panel);
        row.Tag(box_value(static_cast<int64_t>(item.id)));
        list.Items().Append(row);
    }

    if (!items.empty()) {
        list.SelectedIndex(0);
    }
    EmptyState().Visibility(items.empty() ? Visibility::Visible : Visibility::Collapsed);
}

void LauncherWindow::UpdateStatus(std::size_t count)
{
    auto const &strings = ::SpotSearching::AppServices::Instance().strings();
    const std::wstring count_text = std::to_wstring(count);
    StatusText().Text(hstring{strings.Format(L"Launcher.Status.Results", {count_text})});
}

void LauncherWindow::OnQueryTextChanged(IInspectable const &, TextChangedEventArgs const &)
{
    if (!view_model_) {
        return;
    }
    auto const text = QueryBox().Text();
    view_model_->OnQueryChanged(std::wstring_view{text.c_str(), text.size()});
}

void LauncherWindow::OnQueryKeyDown(IInspectable const &, Input::KeyRoutedEventArgs const &args)
{
    if (!view_model_) {
        return;
    }

    switch (args.Key()) {
    case winrt::Windows::System::VirtualKey::Enter:
        InvokeSelection(ResultsList().SelectedIndex());
        args.Handled(true);
        break;
    case winrt::Windows::System::VirtualKey::Down:
        view_model_->MoveSelection(1);
        ResultsList().SelectedIndex(view_model_->selected_index());
        args.Handled(true);
        break;
    case winrt::Windows::System::VirtualKey::Up:
        view_model_->MoveSelection(-1);
        ResultsList().SelectedIndex(view_model_->selected_index());
        args.Handled(true);
        break;
    case winrt::Windows::System::VirtualKey::Escape:
        Close();
        args.Handled(true);
        break;
    default:
        break;
    }
}

void LauncherWindow::OnResultClicked(IInspectable const &, ItemClickEventArgs const &args)
{
    std::uint32_t index = 0;
    if (ResultsList().Items().IndexOf(args.ClickedItem(), index)) {
        InvokeSelection(static_cast<int>(index));
    }
}

void LauncherWindow::OnManageClicked(IInspectable const &, RoutedEventArgs const &)
{
    if (!manager_window_) {
        manager_window_ = make<ManagerWindow>();
        auto weak_window = get_weak();
        manager_window_.Closed([weak_window](Window const &, WindowEventArgs const &) {
            if (auto window = weak_window.get()) {
                window->manager_window_ = nullptr;
            }
        });
    }
    manager_window_.Activate();
}

void LauncherWindow::InvokeSelection(int index)
{
    if (!view_model_ || index < 0) {
        return;
    }

    const auto snapshot = view_model_->Snapshot();
    if (static_cast<std::size_t>(index) >= snapshot.size()) {
        return;
    }

    auto const &item = snapshot[static_cast<std::size_t>(index)];
    if (item.target.empty()) {
        return;
    }

    if (!spot::platform::OpenWithShell(std::filesystem::path{item.target})) {
        const std::string target_utf8 = spot::platform::ToUtf8(item.target);
        SPOT_LOG_WARN("无法打开目标：%s", target_utf8.c_str());
        return;
    }

    auto const query = QueryBox().Text();
    ::SpotSearching::AppServices::Instance().RecordInvocation(
        std::wstring_view{query.c_str(), query.size()}, item);
    Close();
}

} // namespace winrt::SpotSearching::implementation
