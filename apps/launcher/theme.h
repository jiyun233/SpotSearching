#pragma once

#include <string_view>

#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Windows.UI.h>

/*
 * 主题选择：core 配置里只存 "system" / "light" / "dark" 三个固定 ASCII 标记，
 * 到外壳层才翻译成 ElementTheme，并且只作用于窗口根元素（Application.RequestedTheme 启动后不可改）。
 */
namespace SpotSearching {

enum class ThemeChoice {
    System,
    Light,
    Dark,
};

ThemeChoice ParseThemeKey(std::string_view key) noexcept;
std::string_view ThemeKeyOf(ThemeChoice choice) noexcept;

/* 解析成实际生效的深/浅色（System 时读应用主题，即系统主题）。 */
bool IsDarkTheme(ThemeChoice choice) noexcept;
bool HighContrastEnabled() noexcept;
bool MotionEnabled();
winrt::Windows::UI::Color SystemColor(int index) noexcept;

void ApplyThemeToElement(winrt::Microsoft::UI::Xaml::FrameworkElement const& root, ThemeChoice choice);

/* 系统材质不可用时的兜底底色：不能让窗口透出桌面。 */
winrt::Windows::UI::Color FallbackSurfaceColor(ThemeChoice choice) noexcept;

} // namespace SpotSearching
