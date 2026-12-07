#include "spot/ui/strings.h"

#include <vector>

namespace spot::ui {

std::wstring Strings::Get(std::wstring_view key) const
{
    if (lookup_) {
        if (std::wstring value = lookup_(key); !value.empty()) {
            return value;
        }
    }
    return std::wstring(key);
}

std::wstring Strings::Format(std::wstring_view key, std::initializer_list<std::wstring_view> args) const
{
    const std::wstring pattern = Get(key);
    std::wstring result;
    result.reserve(pattern.size());

    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == L'{' && i + 2 < pattern.size() && pattern[i + 2] == L'}') {
            if (const wchar_t index_char = pattern[i + 1]; index_char >= L'0' && index_char <= L'9') {
                if (const auto index = static_cast<std::size_t>(index_char - L'0'); index < args.size()) {
                    const std::wstring_view argument = *(args.begin() + static_cast<std::ptrdiff_t>(index));
                    result.append(argument);
                    i += 2;
                    continue;
                }
            }
        }
        result.push_back(pattern[i]);
    }
    return result;
}

} // namespace spot::ui
