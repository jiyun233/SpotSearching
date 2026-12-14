#ifndef SPOT_PLATFORM_UTF_H
#define SPOT_PLATFORM_UTF_H

#include <string>
#include <string_view>

namespace spot::platform {

/* Unicode ordinal comparison without regard to case. */
bool NameLess(std::wstring_view left, std::wstring_view right) noexcept;

/* Win32 <-> UTF-8 转换，唯一允许做宽窄字符串转换的位置。 */
std::string ToUtf8(std::wstring_view text);
std::wstring FromUtf8(std::string_view text);

} // namespace spot::platform

#endif // SPOT_PLATFORM_UTF_H
