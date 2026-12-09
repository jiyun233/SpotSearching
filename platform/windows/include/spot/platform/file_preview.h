#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace spot::platform {

enum class PreviewStatus : std::uint8_t { Text, Image, Unsupported, Unavailable, TooLarge };

struct FilePreview {
    PreviewStatus status;
    std::wstring text;
    std::vector<std::uint8_t> image;
    bool truncated = false;
};

/* May block. Reads only supported local files and caps the number of bytes read. */
FilePreview ReadFilePreview(const std::filesystem::path& path);

} // namespace spot::platform
