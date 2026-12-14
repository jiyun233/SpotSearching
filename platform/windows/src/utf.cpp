#include "spot/platform/utf.h"

#include <windows.h>

#include <limits>

namespace spot::platform {

bool NameLess(std::wstring_view left, std::wstring_view right) noexcept {
    if (left.empty() || right.empty()) {
        return left.empty() && !right.empty();
    }
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                static_cast<int>(right.size()), TRUE) == CSTR_LESS_THAN;
}

std::string ToUtf8(std::wstring_view text) {
    if (text.empty() || text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return {};
    }

    const int length = static_cast<int>(text.size());
    const int required = WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return {};
    }

    std::string result(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), length, result.data(), required, nullptr, nullptr);
    return result;
}

std::wstring FromUtf8(std::string_view text) {
    if (text.empty() || text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return {};
    }

    const int length = static_cast<int>(text.size());
    const int required = MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0);
    if (required <= 0) {
        return {};
    }

    std::wstring result(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), length, result.data(), required);
    return result;
}

} // namespace spot::platform
