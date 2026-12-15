#include "spot/services/content_extractor.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <utility>

#include "spot/platform/file_catalog.h"
#include "spot/platform/file_preview.h"
#include "spot/platform/utf.h"

namespace spot::services {
namespace {

bool IsContinuationByte(char value) {
    return (static_cast<unsigned char>(value) & 0xc0) == 0x80;
}

bool WithinNormalized(const std::filesystem::path& path, const std::filesystem::path& root) {
    const std::wstring& left = path.native();
    const std::wstring& right = root.native();
    return left == right || (left.size() > right.size() && left.starts_with(right) &&
                             (right.ends_with(L"\\") || left[right.size()] == L'\\'));
}

bool IsTextExtension(const std::filesystem::path& path) {
    constexpr std::wstring_view kTextExtensions[] = {L".txt",  L".md",  L".log",  L".json", L".xml", L".csv", L".ini",
                                                     L".yaml", L".yml", L".toml", L".ps1",  L".cpp", L".h",   L".py"};
    std::wstring extension = path.extension().native();
    for (wchar_t& value : extension) {
        if (value >= L'A' && value <= L'Z') {
            value = static_cast<wchar_t>(value - L'A' + L'a');
        }
    }
    return std::ranges::any_of(kTextExtensions, [&](std::wstring_view candidate) { return extension == candidate; });
}

} // namespace

spot_status ExtractContent(const std::filesystem::path& path, ExtractedContent& out) {
    out = {};
    /* 先按扩展名过滤：图片等二进制文件不应被读入内存后再丢弃。 */
    if (!IsTextExtension(path)) {
        return SPOT_ERR_UNSUPPORTED;
    }
    const spot::platform::FilePreview preview = spot::platform::ReadFilePreview(path);
    switch (preview.status) {
    case spot::platform::PreviewStatus::Text:
        out.text = spot::platform::ToUtf8(preview.text);
        out.truncated = preview.truncated;
        return SPOT_OK;
    case spot::platform::PreviewStatus::Unsupported:
        return SPOT_ERR_UNSUPPORTED;
    case spot::platform::PreviewStatus::Image:
    case spot::platform::PreviewStatus::Unavailable:
    case spot::platform::PreviewStatus::TooLarge:
        return SPOT_ERR_IO;
    }
    return SPOT_ERR_IO;
}

std::vector<std::string> ChunkContent(std::string_view text, std::size_t max_bytes, std::size_t overlap) {
    std::vector<std::string> chunks;
    if (text.empty()) {
        return chunks;
    }
    max_bytes = std::max<std::size_t>(max_bytes, 4);
    overlap = std::min(overlap, max_bytes / 2);

    std::size_t position = 0;
    while (position < text.size()) {
        std::size_t end = std::min(text.size(), position + max_bytes);
        if (end < text.size()) {
            while (end > position && IsContinuationByte(text[end])) {
                --end;
            }
            if (end == position) {
                end = std::min(text.size(), position + max_bytes);
            }
        }
        std::string_view piece = text.substr(position, end - position);
        const auto first = piece.find_first_not_of(" \t\r\n");
        if (first != std::string_view::npos) {
            piece = piece.substr(first);
            const auto last = piece.find_last_not_of(" \t\r\n");
            piece = piece.substr(0, last + 1);
            if (!piece.empty()) {
                chunks.push_back(std::string(piece));
            }
        }
        if (end >= text.size()) {
            break;
        }
        std::size_t next = end > overlap ? end - overlap : position + 1;
        while (next > position && IsContinuationByte(text[next])) {
            --next;
        }
        if (next <= position) {
            next = end;
        }
        position = next;
    }
    return chunks;
}

std::string ContentHash(std::string_view text) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char byte : text) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    char buffer[17]{};
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
    return buffer;
}

bool IsAuthorizedContentPath(std::string_view utf8_path, const std::vector<std::string>& authorized_dirs) {
    if (utf8_path.empty() || authorized_dirs.empty()) {
        return false;
    }
    const auto path = spot::platform::NormalizeFilePath(spot::platform::FromUtf8(utf8_path));
    if (path.empty()) {
        return false;
    }
    for (const std::string& directory : authorized_dirs) {
        if (directory.empty()) {
            continue;
        }
        const auto root = spot::platform::NormalizeFilePath(spot::platform::FromUtf8(directory));
        if (!root.empty() && WithinNormalized(path, root)) {
            return true;
        }
    }
    return false;
}

} // namespace spot::services
