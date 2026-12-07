#pragma once

/*
 * 外壳共用的前置头：每个 .cpp 第一行 include 它。
 *
 * WinUI 的 cppwinrt 投影很大（预编译头实测可达 ~1 GB），且 MSBuild 下 pch.cpp
 * 与普通编译单元的宏表不一致会触发 C1853（表现为 cl 长时间无输出、CPU 接近 0），
 * 因此本项目不启用预编译头，只把它当普通公共头使用。
 * 只有个别 .cpp 需要的头请放在对应文件里，避免拖慢每个编译单元。
 */

#include <windows.h>
#include <unknwn.h>
#include <restrictederrorinfo.h>
#include <hstring.h>

#undef GetCurrentTime

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.ApplicationModel.Resources.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
/* SelectedIndex / Click 等成员在 Primitives 里才有定义，缺了会报 C3779。 */
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
/* 运行时 XAML 没有 XAML 编译产物，XamlControlsResources 依赖这里的元数据提供器。 */
#include <winrt/Microsoft.UI.Xaml.XamlTypeInfo.h>
