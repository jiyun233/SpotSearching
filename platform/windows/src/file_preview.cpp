#include "spot/platform/file_preview.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "spot/platform/utf.h"

namespace spot::platform {
namespace {
constexpr DWORD kTextLimit = 32 * 1024;
constexpr DWORD kImageLimit = 8 * 1024 * 1024;
constexpr std::array<std::wstring_view, 14> kTextExtensions{L".txt", L".md",  L".log",  L".json", L".xml",
                                                            L".csv", L".ini", L".yaml", L".yml",  L".toml",
                                                            L".ps1", L".cpp", L".h",    L".py"};
constexpr std::array<std::wstring_view, 5> kImageExtensions{L".png", L".jpg", L".jpeg", L".bmp", L".gif"};

bool Supported(std::wstring_view extension, std::span<const std::wstring_view> candidates) {
    return std::ranges::any_of(candidates, [&](std::wstring_view candidate) {
        return CompareStringOrdinal(extension.data(), static_cast<int>(extension.size()), candidate.data(),
                                    static_cast<int>(candidate.size()), TRUE) == CSTR_EQUAL;
    });
}

FilePreview DecodeText(std::span<const std::uint8_t> bytes, bool truncated) {
    std::wstring text;
    if (bytes.size() >= 2 && ((bytes[0] == 0xff && bytes[1] == 0xfe) || (bytes[0] == 0xfe && bytes[1] == 0xff))) {
        const bool little = bytes[0] == 0xff;
        if (!truncated && bytes.size() % 2 != 0) {
            return {PreviewStatus::Unsupported};
        }
        for (std::size_t i = 2; i + 1 < bytes.size(); i += 2) {
            const auto first = static_cast<std::uint32_t>(bytes[i]);
            const auto second = static_cast<std::uint32_t>(bytes[i + 1]);
            const auto unit = little ? first | (second << 8u) : (first << 8u) | second;
            text.push_back(static_cast<wchar_t>(unit));
        }
        if (truncated && !text.empty() && text.back() >= 0xd800 && text.back() <= 0xdbff) {
            text.pop_back();
        }
    } else {
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) {
            bytes = bytes.subspan(3);
        }
        if (!bytes.empty()) {
            auto length = static_cast<int>(bytes.size());
            const auto* raw = reinterpret_cast<const char*>(bytes.data());
            for (int retry = 0; retry <= (truncated ? 3 : 0) && length > 0; ++retry, --length) {
                if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw, length, nullptr, 0) != 0) {
                    text = FromUtf8(std::string_view{raw, static_cast<std::size_t>(length)});
                    break;
                }
            }
            if (text.empty()) {
                return {PreviewStatus::Unsupported};
            }
        }
    }
    // Reject binary controls and unpaired UTF-16 surrogates before passing text to XAML.
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto unit = text[i];
        if ((unit < L' ' && unit != L'\t' && unit != L'\r' && unit != L'\n') || (unit >= 0xdc00 && unit <= 0xdfff)) {
            return {PreviewStatus::Unsupported};
        }
        if (unit >= 0xd800 && unit <= 0xdbff) {
            ++i;
            if (i == text.size() || text[i] < 0xdc00 || text[i] > 0xdfff) {
                return {PreviewStatus::Unsupported};
            }
        }
    }
    return {PreviewStatus::Text, std::move(text), {}, truncated};
}
} // namespace

FilePreview ReadFilePreview(const std::filesystem::path& path) {
    const auto extension = path.extension();
    const bool image = Supported(extension.native(), kImageExtensions);
    if (!image && !Supported(extension.native(), kTextExtensions)) {
        return {PreviewStatus::Unsupported};
    }
    const auto drive = GetDriveTypeW(path.root_path().c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK && drive != DRIVE_CDROM) {
        return {PreviewStatus::Unavailable};
    }
    const HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return {PreviewStatus::Unavailable};
    }
    const std::unique_ptr<void, decltype(&CloseHandle)> file{raw, CloseHandle};
    BY_HANDLE_FILE_INFORMATION info{};
    constexpr DWORD excluded = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY |
                               FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN;
    if (GetFileType(raw) != FILE_TYPE_DISK || !GetFileInformationByHandle(raw, &info) ||
        (info.dwFileAttributes & excluded) != 0) {
        return {PreviewStatus::Unavailable};
    }
    const auto size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32u) | info.nFileSizeLow;
    if (image && size > kImageLimit) {
        return {PreviewStatus::TooLarge};
    }
    const auto limit = image ? kImageLimit : kTextLimit;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::min<std::uint64_t>(size, limit)));
    DWORD read = 0;
    if (!bytes.empty() && !ReadFile(raw, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) {
        return {PreviewStatus::Unavailable};
    }
    bytes.resize(read);
    if (image) {
        return {PreviewStatus::Image, {}, std::move(bytes)};
    }
    return DecodeText(bytes, size > kTextLimit);
}

} // namespace spot::platform
