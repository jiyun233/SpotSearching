#pragma once

#include <string_view>

#include <winrt/Microsoft.UI.Xaml.h>

/*
 * 运行时 XAML：布局文件不参与编译，启动时从 exe 同目录的 xaml\<file_name> 读取。
 * 这样 WinUI 外壳不再依赖 XAML 编译工具链（VS Build Tools 下缺少 UAP 平台工具）。
 *
 * 失败一律抛 winrt::hresult_error，由 App::OnLaunched 就地捕获并记日志。
 */
winrt::Microsoft::UI::Xaml::FrameworkElement LoadXamlLayout(std::wstring_view file_name);

/* 按 x:Name 取控件；布局与代码不同步时同样抛错，早失败而非空指针。 */
template <typename T> T FindNamed(winrt::Microsoft::UI::Xaml::FrameworkElement const& root, std::wstring_view name) {
    auto const found = root.FindName(winrt::hstring{name});
    if (!found) {
        throw winrt::hresult_error(E_FAIL, winrt::hstring{L"XAML 缺少命名元素："} + winrt::hstring{name});
    }
    return found.as<T>();
}
