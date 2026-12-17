#ifndef SPOT_UI_LAUNCHER_VIEW_MODEL_H
#define SPOT_UI_LAUNCHER_VIEW_MODEL_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "spot/search/result.h"
#include "spot/services/search_coordinator.h"
#include "spot/ui/strings.h"

/*
 * Launcher 的视图模型：与 WinUI 无关的纯 C++，可直接被单元测试驱动。
 *
 * 线程模型：
 *   - OnQueryChanged / MoveSelection / Snapshot 由 UI 线程调用；
 *   - 搜索结果可能在 worker 线程到达，内部加锁合并；
 *   - UpdateHandler 在结果到达的线程上触发，UI 层必须 DispatcherQueue 切回 UI 线程。
 */
namespace spot::ui {

struct LauncherItem {
    std::uint64_t id = 0;
    spot_item_kind kind = SPOT_ITEM_UNKNOWN;
    spot_source source = SPOT_SOURCE_FAST;
    std::uint32_t score = 0;
    std::wstring title;
    std::wstring subtitle;
    std::wstring target;
    std::wstring badge;
};

class LauncherViewModel : public std::enable_shared_from_this<LauncherViewModel> {
  public:
    using UpdateHandler = std::function<void(const std::vector<LauncherItem>& items, bool is_final)>;

    /* 只能通过 Create 构造：异步回调依赖 shared_ptr 所有权。 */
    static std::shared_ptr<LauncherViewModel> Create(services::SearchCoordinator& coordinator, Strings strings);

    ~LauncherViewModel() = default;

    LauncherViewModel(const LauncherViewModel&) = delete;
    LauncherViewModel& operator=(const LauncherViewModel&) = delete;

    void SetUpdateHandler(UpdateHandler handler);

    void OnQueryChanged(std::wstring_view query);
    void Reset();

    std::vector<LauncherItem> Snapshot() const;
    std::size_t size() const;

    /* 当前查询是否仍在等待任何来源的最终批次（AI/深度搜索）。 */
    bool searching() const;

    int selected_index() const;
    void MoveSelection(int delta);

  private:
    LauncherViewModel(services::SearchCoordinator& coordinator, Strings strings);

    void ApplyBatch(const services::SearchBatch& batch, std::uint64_t generation);
    std::wstring SourceBadge(spot_source source) const;

    services::SearchCoordinator& coordinator_;
    Strings strings_;

    mutable std::mutex mutex_;
    UpdateHandler handler_;
    std::vector<services::SearchItem> raw_items_; /* 未融合的跨层原始候选 */
    std::vector<LauncherItem> items_;
    std::uint64_t applied_query_id_ = 0;
    std::uint64_t generation_ = 0;
    std::uint64_t fusion_generation_ = 0;
    bool sort_by_name_ = false;
    bool searching_ = false;
    int selected_index_ = 0;
};

} // namespace spot::ui

#endif // SPOT_UI_LAUNCHER_VIEW_MODEL_H
