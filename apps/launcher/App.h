#pragma once

#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.XamlTypeInfo.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.UI.ViewManagement.h>

#include "LauncherWindow.h"
#include "ManagerWindow.h"

/*
 * 应用对象：不使用 XAML 代码生成（.g.h / .g.cpp），界面在运行时由 XamlReader 载入。
 *
 * 除 ApplicationT（提供 OnLaunched 回调）外还必须实现 IXamlMetadataProvider：
 * 正常情况下它由 XAML 编译器生成，缺失时 WinUI 解析不到自身控件类型与主题资源，
 * XamlControlsResources 会抛 “Cannot find a resource with the given key:
 * AcrylicBackgroundFillColorDefaultBrush”。
 *
 * 窗口生命周期：
 *   - Launcher 只创建一次、从不销毁，隐藏态驻留，靠全局快捷键/托盘唤醒；
 *   - Manager 按需创建，关闭后置空，下次从托盘点开时重建。
 */
namespace winrt::SpotSearching::implementation {

struct App : winrt::Microsoft::UI::Xaml::ApplicationT<App, winrt::Microsoft::UI::Xaml::Markup::IXamlMetadataProvider> {
    explicit App(bool startup);

    void OnLaunched(winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs const& args);

    winrt::Microsoft::UI::Xaml::Markup::IXamlType GetXamlType(
        winrt::Windows::UI::Xaml::Interop::TypeName const& type) const;
    winrt::Microsoft::UI::Xaml::Markup::IXamlType GetXamlType(winrt::hstring const& full_name) const;
    winrt::com_array<winrt::Microsoft::UI::Xaml::Markup::XmlnsDefinition> GetXmlnsDefinitions();

  private:
    void ApplyThemeResources();
    void StartShellEvents();

    void ShowLauncher();
    void OpenSettings();
    void ExitApp();

    /* 主题变化后重刷所有已创建窗口（launcher 常驻，manager 可能为 nullptr）。 */
    void ApplyThemeToWindows();
    void ApplyLanguageToWindows();

    /* 启动后在后台检查更新；发现新版本时只发托盘通知，安装由用户在设置页确认。 */
    winrt::fire_and_forget CheckForUpdates();

    winrt::Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider metadata_provider_{nullptr};
    winrt::com_ptr<::SpotSearching::LauncherWindow> launcher_;
    winrt::com_ptr<::SpotSearching::ManagerWindow> manager_;
    winrt::Windows::UI::ViewManagement::AccessibilitySettings accessibility_{nullptr};
    winrt::Windows::UI::ViewManagement::AccessibilitySettings::HighContrastChanged_revoker contrast_changed_;
    winrt::Windows::UI::ViewManagement::UISettings ui_settings_{nullptr};
    winrt::Windows::UI::ViewManagement::IUISettings6::AnimationsEnabledChanged_revoker animations_changed_;
    bool startup_ = false;
    bool exiting_ = false;
};

} // namespace winrt::SpotSearching::implementation
