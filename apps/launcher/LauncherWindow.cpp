#include "shell_common.h"

#include "LauncherWindow.h"

#include <filesystem>
#include <string>
#include <utility>

#include "ManagerWindow.h"
#include "app_services.h"
#include "spot/common/log.h"
#include "spot/platform/shell.h"
#include "spot/platform/utf.h"
#include "xaml_loader.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace SpotSearching {

LauncherWindow::LauncherWindow() {
    root_ = LoadXamlLayout(L"LauncherWindow.xaml");

    window_ = Window{};
    window_.Title(L"SpotSearching");
    window_.Content(root_);
    window_.AppWindow().Resize({720, 480});

    headline_ = FindNamed<TextBlock>(root_, L"Headline");
    query_box_ = FindNamed<TextBox>(root_, L"QueryBox");
    results_list_ = FindNamed<ListView>(root_, L"ResultsList");
    empty_state_ = FindNamed<TextBlock>(root_, L"EmptyState");
    status_text_ = FindNamed<TextBlock>(root_, L"StatusText");
    manage_button_ = FindNamed<Button>(root_, L"ManageButton");

    auto& services = ::SpotSearching::AppServices::Instance();
    view_model_ = services.launcher();

    ApplyLocalizedText();
    BindEvents();

    auto dispatcher = window_.DispatcherQueue();
    auto weak_self = get_weak();
    view_model_->SetUpdateHandler(
        [dispatcher, weak_self](std::vector<spot::ui::LauncherItem> const& items, bool is_final) {
            if (!dispatcher) {
                return;
            }
            std::vector<spot::ui::LauncherItem> snapshot = items;
            /* 结果在 worker 线程产生，必须切回 UI 线程再碰 XAML。 */
            dispatcher.TryEnqueue([weak_self, snapshot = std::move(snapshot), is_final]() {
                if (auto self = weak_self.get()) {
                    self->RenderItems(snapshot);
                    if (is_final) {
                        self->UpdateStatus(snapshot.size());
                    }
                }
            });
        });

    query_box_.Focus(FocusState::Programmatic);
}

void LauncherWindow::Activate() {
    window_.Activate();
}

void LauncherWindow::BindEvents() {
    query_box_.TextChanged({this, &LauncherWindow::OnQueryTextChanged});
    query_box_.KeyDown({this, &LauncherWindow::OnQueryKeyDown});
    results_list_.ItemClick({this, &LauncherWindow::OnResultClicked});
    manage_button_.Click({this, &LauncherWindow::OnManageClicked});
    window_.Closed({this, &LauncherWindow::OnClosed});
}

void LauncherWindow::ApplyLocalizedText() {
    auto const& strings = ::SpotSearching::AppServices::Instance().strings();
    headline_.Text(hstring{strings.Get(L"Launcher.Headline")});
    query_box_.PlaceholderText(hstring{strings.Get(L"Launcher.Placeholder")});
    empty_state_.Text(hstring{strings.Get(L"Launcher.EmptyState")});
    manage_button_.Content(box_value(strings.Get(L"Launcher.Manage")));
    status_text_.Text(hstring{strings.Get(L"Launcher.Status.Hint")});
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

        ListViewItem row;
        row.Content(panel);
        row.Tag(box_value(static_cast<int64_t>(item.id)));
        list.Items().Append(row);
    }

    if (!items.empty()) {
        list.SelectedIndex(0);
    }
    empty_state_.Visibility(items.empty() ? Visibility::Visible : Visibility::Collapsed);
}

void LauncherWindow::UpdateStatus(std::size_t count) {
    auto const& strings = ::SpotSearching::AppServices::Instance().strings();
    const std::wstring count_text = std::to_wstring(count);
    status_text_.Text(hstring{strings.Format(L"Launcher.Status.Results", {count_text})});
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
        window_.Close();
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

void LauncherWindow::OnManageClicked(IInspectable const&, RoutedEventArgs const&) {
    if (!manager_) {
        manager_ = winrt::make_self<ManagerWindow>();
        auto weak_self = get_weak();
        manager_->window().Closed([weak_self](IInspectable const&, WindowEventArgs const&) {
            if (auto self = weak_self.get()) {
                self->manager_ = nullptr;
            }
        });
    }
    manager_->Activate();
}

void LauncherWindow::OnClosed(IInspectable const&, WindowEventArgs const&) {
    ::SpotSearching::AppServices::Teardown();
    if (auto app = Application::Current()) {
        app.Exit();
    }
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
    window_.Close();
}

} // namespace SpotSearching
