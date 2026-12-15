#pragma once

#include <optional>
#include <string>
#include <vector>

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Windows.Foundation.h>

#include "spot/common/status.h"
#include "app_services.h"
#include "theme.h"

namespace SpotSearching {

/*
 * 管理窗口：布局来自 xaml\ManagerWindow.xaml（运行时载入）。
 * 使用 Mica 材质 + 自定义标题栏（拖动区是 XAML 里的 TitleBarDragArea）。
 * 现有设置页涵盖快捷键、主题、本地索引与搜索。
 */
struct ManagerWindow : winrt::implements<ManagerWindow, winrt::Windows::Foundation::IInspectable> {
    ManagerWindow();

    void Activate();
    void ApplyLocalizedText();

    /* 应用到本窗口：根元素主题、标题栏按钮配色、系统材质缺失时的兜底底色。 */
    void ApplyTheme(ThemeChoice choice);

    winrt::Microsoft::UI::Xaml::Window window() const noexcept {
        return window_;
    }

  private:
    void ApplyChrome();
    void ApplyLocalizedNavigation();
    void LocalizeSearchSettings();
    void RenderFeaturePage();
    winrt::fire_and_forget SaveInterface(InterfaceSettings changes);
    winrt::fire_and_forget SaveAi(AiSettings changes);
    winrt::fire_and_forget RefreshFolderContents(std::filesystem::path path, bool models,
                                                 winrt::Microsoft::UI::Xaml::Controls::TextBlock output);
    winrt::fire_and_forget OpenWebQuery(std::wstring query);
    winrt::fire_and_forget CheckForUpdates(bool save_settings, bool enabled, std::string channel,
                                           std::string manifest_url);
    winrt::fire_and_forget InstallUpdate(spot::services::UpdateRelease release);
    winrt::fire_and_forget RollbackTo(std::filesystem::path installer, std::wstring version);
    winrt::fire_and_forget CreateDiagnostics();

    void ShowPage(std::wstring const& tag);
    void LoadGeneralPage();
    winrt::fire_and_forget UpdateStartup(std::optional<bool> enabled);
    void PlayPageAnimation();
    void SyncThemeSelection();

    void BindSearchSettings();
    void LoadIndexDirectories();
    void RefreshIndexStatus();
    void UpdateSettingsControls();
    winrt::fire_and_forget PickDirectory();
    winrt::fire_and_forget PickContentDirectory();
    winrt::fire_and_forget SaveSettings(int max_results, std::optional<std::vector<std::string>> directories);
    void SaveResultLimit();
    void RemoveDirectory();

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
    winrt::Microsoft::UI::Xaml::Controls::Border feature_card_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel feature_panel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock feature_feedback_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ComboBox feature_choice_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button feature_save_{nullptr};
    std::wstring active_page_;

    winrt::Microsoft::UI::Xaml::Controls::StackPanel general_panel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::CheckBox startup_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button save_startup_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock startup_feedback_{nullptr};
    bool startup_busy_ = false;
    bool startup_known_ = false;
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

    winrt::Microsoft::UI::Xaml::Controls::StackPanel index_panel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel search_panel_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock index_state_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock index_count_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ListView custom_locations_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button index_pause_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button index_rebuild_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button add_location_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button remove_location_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock index_feedback_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::CheckBox search_apps_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::CheckBox search_files_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::CheckBox search_windows_search_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ComboBox result_order_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBox result_limit_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button save_result_limit_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock search_feedback_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock update_feedback_{nullptr};
    bool update_busy_ = false;
    winrt::Microsoft::UI::Xaml::DispatcherTimer index_timer_{nullptr};
    std::vector<std::string> custom_directories_;
    bool saving_ = false;
    bool picking_ = false;
    bool closed_ = false;

    winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard page_storyboard_{nullptr};
    bool has_backdrop_ = false;
    /* LoadGeneralPage/SyncThemeSelection 回填下拉框时会再次触发 SelectionChanged。 */
    bool suppress_theme_event_ = false;
};

} // namespace SpotSearching
