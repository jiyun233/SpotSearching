#include "spot/ui/launcher_view_model.h"

#include <algorithm>
#include <utility>

#include "spot/platform/utf.h"
#include "spot/services/search_fusion.h"

namespace spot::ui {
namespace {

void SortForDisplay(std::vector<LauncherItem>& items, bool by_name) {
    if (by_name) {
        std::stable_sort(items.begin(), items.end(), [](const LauncherItem& a, const LauncherItem& b) {
            return platform::NameLess(a.title, b.title);
        });
    }
}

std::wstring_view SourceKey(spot_source source) {
    switch (source) {
    case SPOT_SOURCE_CACHE:
        return L"Source.Cache";
    case SPOT_SOURCE_FAST:
        return L"Source.Fast";
    case SPOT_SOURCE_INDEX:
        return L"Source.Index";
    case SPOT_SOURCE_DEEP:
        return L"Source.Deep";
    case SPOT_SOURCE_PLUGIN:
        return L"Source.Plugin";
    case SPOT_SOURCE_WEB:
        return L"Source.Web";
    default:
        return L"Source.Unknown";
    }
}

} // namespace

std::shared_ptr<LauncherViewModel> LauncherViewModel::Create(services::SearchCoordinator& coordinator,
                                                             Strings strings) {
    /* 不用 make_shared：构造函数私有，需要对 shared_ptr 可见。 */
    return std::shared_ptr<LauncherViewModel>(new LauncherViewModel(coordinator, std::move(strings)));
}

LauncherViewModel::LauncherViewModel(services::SearchCoordinator& coordinator, Strings strings)
    : coordinator_(coordinator), strings_(std::move(strings)) {}

void LauncherViewModel::SetUpdateHandler(UpdateHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    handler_ = std::move(handler);
}

void LauncherViewModel::OnQueryChanged(std::wstring_view query) {
    std::uint64_t generation = 0;
    {
        std::lock_guard lock(mutex_);
        generation = ++generation_;
        raw_items_.clear();
        items_.clear();
        searching_ = true;
        selected_index_ = 0;
    }
    std::weak_ptr<LauncherViewModel> weak = weak_from_this();
    const auto id =
        coordinator_.Submit(platform::ToUtf8(query), [weak, generation](const services::SearchBatch& batch) {
            if (auto self = weak.lock()) {
                self->ApplyBatch(batch, generation);
            }
        });
    if (id == 0) {
        services::SearchBatch empty;
        empty.query_id = coordinator_.last_query_id();
        empty.is_final = true;
        ApplyBatch(empty, generation);
    }
}

void LauncherViewModel::Reset() {
    coordinator_.Cancel(coordinator_.last_query_id());

    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_;
    ++fusion_generation_;
    raw_items_.clear();
    items_.clear();
    searching_ = false;
    selected_index_ = 0;
    applied_query_id_ = 0;
}

void LauncherViewModel::ApplyBatch(const services::SearchBatch& batch, std::uint64_t generation) {
    UpdateHandler handler;
    std::vector<LauncherItem> snapshot;
    const std::size_t limit = coordinator_.max_results();
    std::vector<services::SearchItem> fused;
    std::uint64_t fusion_id = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_) {
            return;
        }
        if (batch.query_id != applied_query_id_) {
            /* 旧查询批次直接丢弃；新查询到来时先清空上一轮结果。 */
            if (batch.query_id < applied_query_id_) {
                return;
            }
            applied_query_id_ = batch.query_id;
            raw_items_.clear();
            items_.clear();
            selected_index_ = 0;
        }
        searching_ = !batch.is_final;
        raw_items_.insert(raw_items_.end(), batch.items.begin(), batch.items.end());
        /* 保留未融合的原始候选：后续批次到达时重新按规范化 key 去重并计算跨层共识分，
         * 避免在已加过共识分的结果上重复重评分。 */
        std::vector<services::SearchItem> candidates = raw_items_;
        services::FuseSearchResults(candidates, limit);
        fused = std::move(candidates);
        sort_by_name_ = batch.sort_by_name;
        fusion_id = ++fusion_generation_;
    }

    /* UTF 转换和资源查找在锁外完成，输入/重置不等待 worker 的文案加载。 */
    std::vector<LauncherItem> converted;
    converted.reserve(fused.size());
    for (const services::SearchItem& incoming : fused) {
        LauncherItem item;
        item.id = incoming.id;
        item.kind = incoming.kind;
        item.source = incoming.source;
        item.score = incoming.score;
        item.title = platform::FromUtf8(incoming.title);
        item.subtitle = platform::FromUtf8(incoming.subtitle);
        item.target = platform::FromUtf8(incoming.target);
        item.badge = SourceBadge(incoming.source);
        converted.push_back(std::move(item));
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_ || fusion_id != fusion_generation_) {
            return;
        }
        items_ = std::move(converted);
        if (!items_.empty() && selected_index_ >= static_cast<int>(items_.size())) {
            selected_index_ = static_cast<int>(items_.size()) - 1;
        }
        snapshot = items_;
        handler = handler_;
    }

    if (handler) {
        SortForDisplay(snapshot, batch.sort_by_name);
        handler(snapshot, batch.is_final);
    }
}

std::vector<LauncherItem> LauncherViewModel::Snapshot() const {
    std::vector<LauncherItem> snapshot;
    bool by_name = false;
    {
        std::lock_guard lock(mutex_);
        snapshot = items_;
        by_name = sort_by_name_;
    }
    SortForDisplay(snapshot, by_name);
    return snapshot;
}

std::size_t LauncherViewModel::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_.size();
}

bool LauncherViewModel::searching() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return searching_;
}

int LauncherViewModel::selected_index() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return selected_index_;
}

void LauncherViewModel::MoveSelection(int delta) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (items_.empty()) {
        selected_index_ = 0;
        return;
    }
    int next = selected_index_ + delta;
    if (next < 0) {
        next = 0;
    }
    if (next >= static_cast<int>(items_.size())) {
        next = static_cast<int>(items_.size()) - 1;
    }
    selected_index_ = next;
}

std::wstring LauncherViewModel::SourceBadge(spot_source source) const {
    return strings_.Get(SourceKey(source));
}

} // namespace spot::ui
