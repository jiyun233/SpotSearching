#pragma once

#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.XamlTypeInfo.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

#include "LauncherWindow.h"

/*
 * 应用对象：不使用 XAML 代码生成（.g.h / .g.cpp），界面在运行时由 XamlReader 载入。
 *
 * 除 ApplicationT（提供 OnLaunched 回调）外还必须实现 IXamlMetadataProvider：
 * 正常情况下它由 XAML 编译器生成，缺失时 WinUI 解析不到自身控件类型与主题资源，
 * XamlControlsResources 会抛 “Cannot find a resource with the given key:
 * AcrylicBackgroundFillColorDefaultBrush”。
 */
namespace winrt::SpotSearching::implementation {

struct App : winrt::Microsoft::UI::Xaml::ApplicationT<App, winrt::Microsoft::UI::Xaml::Markup::IXamlMetadataProvider> {
    App();

    void OnLaunched(winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs const& args);

    winrt::Microsoft::UI::Xaml::Markup::IXamlType GetXamlType(winrt::Windows::UI::Xaml::Interop::TypeName const& type);
    winrt::Microsoft::UI::Xaml::Markup::IXamlType GetXamlType(winrt::hstring const& full_name);
    winrt::com_array<winrt::Microsoft::UI::Xaml::Markup::XmlnsDefinition> GetXmlnsDefinitions();

  private:
    bool EnsureSingleInstance();
    void ApplyThemeResources();

    winrt::Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider metadata_provider_{nullptr};
    winrt::com_ptr<::SpotSearching::LauncherWindow> launcher_;
    HANDLE single_instance_mutex_{nullptr};
};

} // namespace winrt::SpotSearching::implementation
