#include "shell_common.h"

#include "theme.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace SpotSearching {
namespace {

bool SystemPrefersDark() {
    auto const app = Application::Current();
    return app && app.RequestedTheme() == ApplicationTheme::Dark;
}

} // namespace

ThemeChoice ParseThemeKey(std::string_view key) noexcept {
    if (key == "light") {
        return ThemeChoice::Light;
    }
    if (key == "dark") {
        return ThemeChoice::Dark;
    }
    return ThemeChoice::System;
}

std::string_view ThemeKeyOf(ThemeChoice choice) noexcept {
    switch (choice) {
    case ThemeChoice::Light:
        return "light";
    case ThemeChoice::Dark:
        return "dark";
    default:
        return "system";
    }
}

bool IsDarkTheme(ThemeChoice choice) noexcept {
    switch (choice) {
    case ThemeChoice::Light:
        return false;
    case ThemeChoice::Dark:
        return true;
    default:
        return SystemPrefersDark();
    }
}

void ApplyThemeToElement(FrameworkElement const& root, ThemeChoice choice) {
    if (!root) {
        return;
    }
    switch (choice) {
    case ThemeChoice::Light:
        root.RequestedTheme(ElementTheme::Light);
        break;
    case ThemeChoice::Dark:
        root.RequestedTheme(ElementTheme::Dark);
        break;
    default:
        root.RequestedTheme(ElementTheme::Default);
        break;
    }
}

winrt::Windows::UI::Color FallbackSurfaceColor(ThemeChoice choice) noexcept {
    if (IsDarkTheme(choice)) {
        return winrt::Windows::UI::Color{255, 26, 26, 30};
    }
    return winrt::Windows::UI::Color{255, 249, 249, 249};
}

} // namespace SpotSearching
