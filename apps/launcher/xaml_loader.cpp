#include "shell_common.h"

#include "xaml_loader.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "spot/platform/utf.h"

namespace {

std::filesystem::path ExeDirectory() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    return std::filesystem::path{buffer}.parent_path();
}

} // namespace

winrt::Microsoft::UI::Xaml::FrameworkElement LoadXamlLayout(std::wstring_view file_name) {
    const std::filesystem::path path = ExeDirectory() / L"xaml" / file_name;

    std::ifstream stream{path, std::ios::binary};
    if (!stream) {
        throw winrt::hresult_error(E_INVALIDARG, winrt::hstring{L"找不到布局文件："} + winrt::hstring{path.wstring()});
    }
    std::string text{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.erase(0, 3);
    }

    return winrt::Microsoft::UI::Xaml::Markup::XamlReader::Load(spot::platform::FromUtf8(text))
        .as<winrt::Microsoft::UI::Xaml::FrameworkElement>();
}
