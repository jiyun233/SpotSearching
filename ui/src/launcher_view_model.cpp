#include "spot/ui/launcher_view_model.h"

#include <algorithm>
#include <utility>

#include "spot/platform/utf.h"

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
        items_.clear();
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
    items_.clear();
    selected_index_ = 0;
    applied_query_id_ = 0;
}

void LauncherViewModel::ApplyBatch(const services::SearchBatch& batch, std::uint64_t generation) {
    UpdateHandler handler;
    std::vector<LauncherItem> snapshot;
    const std::size_t limit = coordinator_.max_results();
    /* UTF 转换和资源查找在锁外完成，输入/重置不等待 worker 的文案加载。 */
    std::vector<LauncherItem> converted;
    converted.reserve(batch.items.size());
    for (const services::SearchItem& incoming : batch.items) {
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

        if (generation != generation_) {
            return;
        }

        if (batch.query_id != applied_query_id_) {
            /* 旧查询批次直接丢弃；新查询到来时先清空上一轮结果。 */
            if (batch.query_id < applied_query_id_) {
                return;
            }
            applied_query_id_ = batch.query_id;
            items_.clear();
            selected_index_ = 0;
        }

        for (LauncherItem& item : converted) {
            const auto existing = std::find_if(items_.begin(), items_.end(), [&item](const LauncherItem& candidate) {
                return candidate.id == item.id;
            });
            if (existing == items_.end()) {
                items_.push_back(std::move(item));
            } else if (item.score >= existing->score) {
                /* 同一 id 由高分辨率来源覆盖低分辨率来源。 */
                *existing = std::move(item);
            }
        }

        std::stable_sort(items_.begin(), items_.end(), [](const LauncherItem& left, const LauncherItem& right) {
            if (left.score != right.score) {
                return left.score > right.score;
            }
            return left.id < right.id;
        });

        if (items_.size() > limit) {
            items_.resize(limit);
        }

        if (!items_.empty() && selected_index_ >= static_cast<int>(items_.size())) {
            selected_index_ = static_cast<int>(items_.size()) - 1;
        }

        snapshot = items_;
        sort_by_name_ = batch.sort_by_name;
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
