#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include <winrt/Microsoft.UI.Xaml.Media.h>

namespace SpotSearching {

/*
 * 结果图标：按目标路径（快捷方式/exe/文件）从 Shell 取 32×32 图标，
 * 转成 WriteableBitmap 并缓存。必须在 UI 线程调用（创建 XAML 对象）。
 */
class IconProvider {
  public:
    winrt::Microsoft::UI::Xaml::Media::ImageSource Get(std::wstring_view target);

  private:
    std::unordered_map<std::wstring, winrt::Microsoft::UI::Xaml::Media::ImageSource> cache_;
};

} // namespace SpotSearching
