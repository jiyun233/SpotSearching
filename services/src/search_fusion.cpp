#include "spot/services/search_fusion.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <unordered_map>
#include <utility>

#include "spot/platform/file_catalog.h"

namespace spot::services {
namespace {

int SourceRank(spot_source source) {
    switch (source) {
    case SPOT_SOURCE_CACHE:
        return 0;
    case SPOT_SOURCE_FAST:
        return 1;
    case SPOT_SOURCE_INDEX:
        return 2;
    case SPOT_SOURCE_DEEP:
        return 3;
    case SPOT_SOURCE_PLUGIN:
        return 4;
    case SPOT_SOURCE_WEB:
        return 5;
    }
    return 0;
}

std::string NormalizeWebUrl(std::string_view text) {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    std::string normalized;
    normalized.reserve(text.size());
    for (const char value : text) {
        normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(value))));
    }
    while (normalized.size() > 1 && normalized.back() == '/') {
        normalized.pop_back();
    }
    return normalized;
}

std::uint32_t SourceBit(spot_source source) {
    switch (source) {
    case SPOT_SOURCE_CACHE:
        return 1u << 0;
    case SPOT_SOURCE_FAST:
        return 1u << 1;
    case SPOT_SOURCE_INDEX:
        return 1u << 2;
    case SPOT_SOURCE_DEEP:
        return 1u << 3;
    case SPOT_SOURCE_PLUGIN:
        return 1u << 4;
    case SPOT_SOURCE_WEB:
        return 1u << 5;
    }
    return 1u << 6;
}

std::uint32_t CountBits(std::uint32_t bits) {
    std::uint32_t count = 0;
    while (bits != 0) {
        count += bits & 1u;
        bits >>= 1u;
    }
    return count;
}

std::string NormalizeTitle(std::string_view text) {
    std::string normalized;
    normalized.reserve(text.size());
    for (const char value : text) {
        normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(value))));
    }
    return normalized;
}

} // namespace

std::string SearchFusionKey(const SearchItem& item) {
    if (!item.target.empty()) {
        if (item.kind == SPOT_ITEM_WEB) {
            return "web:" + NormalizeWebUrl(item.target);
        }
        return "path:" + std::to_string(platform::StablePathId(item.target));
    }
    return "title:" + NormalizeTitle(item.title);
}

void FuseSearchResults(std::vector<SearchItem>& items, std::size_t limit) {
    struct FusedGroup {
        SearchItem item;
        std::uint32_t sources_mask = 0;
    };

    std::vector<FusedGroup> fused;
    fused.reserve(items.size());
    std::unordered_map<std::string, std::size_t> positions;
    positions.reserve(items.size());
    for (SearchItem& item : items) {
        const std::string key = SearchFusionKey(item);
        const auto it = positions.find(key);
        if (it == positions.end()) {
            positions.emplace(key, fused.size());
            FusedGroup group;
            group.item = std::move(item);
            group.sources_mask = SourceBit(group.item.source);
            fused.push_back(std::move(group));
            continue;
        }
        FusedGroup& existing = fused[it->second];
        existing.sources_mask |= SourceBit(item.source);
        if (item.score > existing.item.score ||
            (item.score == existing.item.score && SourceRank(item.source) > SourceRank(existing.item.source))) {
            existing.item = std::move(item);
        }
    }

    std::vector<SearchItem> result;
    result.reserve(fused.size());
    for (FusedGroup& group : fused) {
        const std::uint32_t distinct_sources = CountBits(group.sources_mask);
        if (distinct_sources > 1) {
            const std::uint32_t bonus = (distinct_sources - 1u) * kFusionAgreementBonus > kFusionAgreementBonusMax
                                            ? kFusionAgreementBonusMax
                                            : (distinct_sources - 1u) * kFusionAgreementBonus;
            group.item.score = group.item.score > UINT32_MAX - bonus ? UINT32_MAX : group.item.score + bonus;
        }
        result.push_back(std::move(group.item));
    }
    std::stable_sort(result.begin(), result.end(), [](const SearchItem& left, const SearchItem& right) {
        if (left.score != right.score) {
            return left.score > right.score;
        }
        return left.id < right.id;
    });
    if (result.size() > limit) {
        result.resize(limit);
    }
    items = std::move(result);
}

} // namespace spot::services
