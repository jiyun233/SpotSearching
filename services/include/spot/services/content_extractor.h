#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/status.h"

/*
 * F25 内容提取与分块：只处理平台层支持的纯文本文件（单文件上限由
 * platform::ReadFilePreview 决定，当前 32 KiB），不解析二进制/压缩文档。
 */
namespace spot::services {

constexpr std::size_t kContentChunkBytes = 1200;
constexpr std::size_t kContentChunkOverlap = 200;
constexpr std::size_t kContentMaxChunks = 32;

struct ExtractedContent {
    std::string text;
    bool truncated = false;
};

/* 仅 Text 预览可提取；图片/未知类型返回 SPOT_ERR_UNSUPPORTED。 */
spot_status ExtractContent(const std::filesystem::path& path, ExtractedContent& out);

/* 按 UTF-8 码点边界切块并保留 overlap 字节重叠。 */
std::vector<std::string> ChunkContent(std::string_view text, std::size_t max_bytes = kContentChunkBytes,
                                      std::size_t overlap = kContentChunkOverlap);

/* FNV-1a 64 位内容的十六进制表示，用于判断文件内容是否变化。 */
std::string ContentHash(std::string_view text);

/*
 * 上传/读取授权的唯一判定：路径必须位于显式授权的目录内（ASCII/不变区域
 * 大小写不敏感，按目录边界比较）。授权目录为空时永远返回 false。
 */
bool IsAuthorizedContentPath(std::string_view utf8_path, const std::vector<std::string>& authorized_dirs);

} // namespace spot::services
