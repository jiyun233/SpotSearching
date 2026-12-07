#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

#include "spot/services/search_coordinator.h"
#include "spot/ui/launcher_view_model.h"

namespace {
class TestSource final : public spot::services::DeepSearchSource {
  public:
    std::string_view Name() const noexcept override {
        return "test";
    }
    spot_status Search(std::string_view query, std::size_t limit, const spot::interop::CancelSource& cancel,
                       std::vector<spot::services::SearchItem>& out) override {
        if (query == "old") {
            started.store(true);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!cancel.cancelled() && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            return SPOT_ERR_CANCELLED;
        }
        seen_limit = limit;
        if (query == "error") {
            return SPOT_ERR_IO;
        }
        if (!empty) {
            out = {{42, SPOT_ITEM_FILE, SPOT_SOURCE_INDEX, SPOT_MATCH_EXACT, 700, std::string(query), "", "C:\\file"}};
        }
        return SPOT_OK;
    }
    std::size_t seen_limit = 0;
    std::atomic<bool> started = false;
    bool empty = false;
};

TEST(DeepSearch, EmitsFinalAfterSourcesAndPropagatesLimit) {
    spot::interop::Engine engine;
    spot::interop::QueryCache cache(16);
    spot::services::SearchCoordinator coordinator(engine, cache, nullptr);
    auto source = std::make_shared<TestSource>();
    coordinator.AddDeepSource(source);
    coordinator.SetMaxResults(3);
    std::vector<spot::services::SearchBatch> batches;
    coordinator.Submit("report", [&](const auto& batch) { batches.push_back(batch); });
    ASSERT_EQ(batches.size(), 2u);
    EXPECT_FALSE(batches.front().is_final);
    EXPECT_TRUE(batches.back().is_final);
    ASSERT_EQ(batches.back().items.size(), 1u);
    EXPECT_EQ(batches.back().items.front().title, "report");
    EXPECT_EQ(source->seen_limit, 3u);
    batches.clear();
    coordinator.Submit("error", [&](const auto& batch) { batches.push_back(batch); });
    ASSERT_EQ(batches.size(), 2u);
    EXPECT_TRUE(batches.back().is_final);
    EXPECT_TRUE(batches.back().items.empty());
}

TEST(DeepSearch, SupersededQueryCancelsSourceAndCannotPublishOldBatch) {
    spot::interop::Engine engine;
    spot::interop::QueryCache cache(16);
    auto pool = std::make_shared<spot::interop::ThreadPool>(1, 4);
    spot::services::SearchCoordinator coordinator(engine, cache, pool);
    auto source = std::make_shared<TestSource>();
    coordinator.AddDeepSource(source);
    std::atomic<bool> stale_final = false;
    coordinator.Submit("old", [&](const auto& batch) {
        if (batch.is_final) {
            stale_final.store(true);
        }
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!source->started.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    ASSERT_TRUE(source->started.load());
    std::promise<std::string> finished;
    auto result = finished.get_future();
    coordinator.Submit("new", [&](const auto& batch) {
        if (batch.is_final && !batch.items.empty()) {
            finished.set_value(batch.items.front().title);
        }
    });
    ASSERT_EQ(result.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_EQ(result.get(), "new");
    EXPECT_FALSE(stale_final.load());
}

TEST(DeepSearch, ViewModelMergesApplicationAndFileWithSamePathId) {
    spot::interop::Engine engine;
    spot::interop::QueryCache cache(16);
    spot_item app{};
    app.id = 42;
    app.kind = SPOT_ITEM_APP;
    app.title = spot_str_from_cstr("report");
    app.target = spot_str_from_cstr("C:\\file");
    ASSERT_EQ(engine.add(app), SPOT_OK);
    spot::services::SearchCoordinator coordinator(engine, cache, nullptr);
    coordinator.AddDeepSource(std::make_shared<TestSource>());
    spot::ui::Strings strings;
    const auto model = spot::ui::LauncherViewModel::Create(coordinator, strings);
    model->OnQueryChanged(L"report");
    EXPECT_EQ(model->Snapshot().size(), 1u);
}

TEST(DeepSearch, SnapshotRefreshRerunsActiveQueryButDoesNotReviveCancelledOrEmptyQuery) {
    spot::interop::Engine engine;
    spot::interop::QueryCache cache(16);
    spot::services::SearchCoordinator coordinator(engine, cache, nullptr);
    coordinator.AddDeepSource(std::make_shared<TestSource>());
    int final_batches = 0;
    const auto first = coordinator.Submit("report", [&](const auto& batch) {
        if (batch.is_final) {
            ++final_batches;
        }
    });
    EXPECT_GT(coordinator.Refresh(), first);
    EXPECT_EQ(final_batches, 2);
    coordinator.Cancel(coordinator.last_query_id());
    EXPECT_EQ(coordinator.Refresh(), 0u);
    coordinator.Submit("", [](const auto&) {});
    EXPECT_EQ(coordinator.Refresh(), 0u);

    auto source = std::make_shared<TestSource>();
    spot::services::SearchCoordinator ui_coordinator(engine, cache, nullptr);
    ui_coordinator.AddDeepSource(source);
    const auto model = spot::ui::LauncherViewModel::Create(ui_coordinator, {});
    model->OnQueryChanged(L"report");
    ASSERT_EQ(model->size(), 1u);
    source->empty = true;
    EXPECT_NE(ui_coordinator.Refresh(), 0u);
    EXPECT_TRUE(model->Snapshot().empty());
    model->Reset();
    EXPECT_EQ(ui_coordinator.Refresh(), 0u);
}
} // namespace
