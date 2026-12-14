#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#include "spot/platform/windows_search.h"
#include "spot/services/search_coordinator.h"

namespace spot::services {

/* Converts one platform hit into a SearchItem. Kept pure so it can be unit-tested. */
SearchItem MakeWindowsSearchItem(const platform::WindowsSearchHit& hit);

/* L3 deep-search source backed by the Windows Search index. */
class WindowsSearchSource final : public DeepSearchSource {
  public:
    std::string_view Name() const noexcept override {
        return "windows_search";
    }

    spot_status Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                       std::vector<SearchItem>& out) override;
};

} // namespace spot::services
