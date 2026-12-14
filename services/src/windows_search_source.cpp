#include "spot/services/windows_search_source.h"

#include <algorithm>
#include <cstdint>
#include <new>
#include <string>
#include <vector>

#include "spot/platform/file_catalog.h"

namespace spot::services {
namespace {

/* L3 补充结果：中低分，始终低于本地 L1/L2 的命中。 */
constexpr std::uint32_t kWindowsSearchScore = 450;

} // namespace

SearchItem MakeWindowsSearchItem(const platform::WindowsSearchHit& hit) {
    SearchItem item;
    item.id = platform::StablePathId(hit.path);
    item.kind = hit.kind;
    item.source = SPOT_SOURCE_DEEP;
    item.match = SPOT_MATCH_SUBSTRING;
    item.score = kWindowsSearchScore;
    item.title = hit.title;
    item.subtitle = hit.subtitle;
    item.target = hit.path;
    return item;
}

spot_status WindowsSearchSource::Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                                        std::vector<SearchItem>& out) {
    out.clear();
    try {
        if (cancel.cancelled()) {
            return SPOT_ERR_CANCELLED;
        }
        if (query.empty() || limit == 0) {
            return SPOT_OK;
        }

        std::vector<platform::WindowsSearchHit> hits;
        const spot_status status = platform::SearchWindowsIndex(query, limit, cancel, hits);
        if (status != SPOT_OK) {
            out.clear();
            return status;
        }

        out.reserve(std::min(hits.size(), limit));
        for (const platform::WindowsSearchHit& hit : hits) {
            if (cancel.cancelled()) {
                out.clear();
                return SPOT_ERR_CANCELLED;
            }
            if (out.size() >= limit) {
                break;
            }
            if (hit.path.empty()) {
                continue;
            }
            out.push_back(MakeWindowsSearchItem(hit));
        }
        return SPOT_OK;
    } catch (const std::bad_alloc&) {
        out.clear();
        return SPOT_ERR_OUT_OF_MEMORY;
    } catch (...) {
        out.clear();
        return SPOT_ERR_INTERNAL;
    }
}

} // namespace spot::services
