#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "spot/core/interop.hpp"

namespace spot::platform {

struct WindowsSearchHit {
    std::string title;
    std::string path; // 完整路径 UTF-8
    std::string subtitle;
    spot_item_kind kind = SPOT_ITEM_FILE;
    std::uint64_t size_bytes = 0;
    std::uint64_t mtime_unix = 0;
};

/* Raw UTF-16 values of one index row; exposed so the row mapper can be unit-tested. */
struct WindowsSearchRow {
    std::wstring_view title;
    std::wstring_view path;
    bool directory = false;
    std::uint64_t size_bytes = 0;
    std::uint64_t mtime_unix = 0;
};

/* Pure helpers: no COM, no global state. */
std::wstring EscapeWindowsSearchLikePattern(std::wstring_view query);
std::wstring BuildWindowsSearchSql(std::wstring_view query, std::size_t limit);
WindowsSearchHit MakeWindowsSearchHit(const WindowsSearchRow& row);

/*
 * Queries the Windows Search index (OLE DB provider Search.CollatorDSO).
 * Never throws; failures degrade silently to a status code (empty out):
 *   - SPOT_OK: 查询完成，out 最多 limit 条（查询为空/limit 为 0 时直接返回空结果）
 *   - SPOT_ERR_CANCELLED: cancel 已被触发
 *   - SPOT_ERR_UNSUPPORTED: 系统未安装/未启用 Windows Search
 *   - SPOT_ERR_IO: COM 或索引读取失败
 */
spot_status SearchWindowsIndex(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                               std::vector<WindowsSearchHit>& out) noexcept;

} // namespace spot::platform
