#include <gtest/gtest.h>

#include <memory>
#include <atomic>
#include <chrono>
#include <future>
#include <latch>
#include <semaphore>
#include <string>
#include <vector>

#include "spot/ui/launcher_view_model.h"

using spot::ui::LauncherItem;
using spot::ui::LauncherViewModel;
using spot::ui::Strings;

namespace {

class LauncherViewModelTest : public ::testing::Test {
  protected:
    void SetUp() override {
        engine = std::make_unique<spot::interop::Engine>();
        cache = std::make_unique<spot::interop::QueryCache>(16);

        spot_item item{};
        item.id = 1;
        item.kind = SPOT_ITEM_APP;
        item.title = spot_str_from_cstr("Visual Studio Code");
        item.subtitle = spot_str_from_cstr("C:/Tools");
        item.target = spot_str_from_cstr("C:/Tools/Code.exe");
        ASSERT_EQ(engine->add(item), SPOT_OK);

        coordinator = std::make_unique<spot::services::SearchCoordinator>(*engine, *cache, nullptr);
        view_model = LauncherViewModel::Create(*coordinator, Strings{});
        view_model->SetUpdateHandler([this](const std::vector<LauncherItem>& items, bool is_final) {
            latest = items;
            final = is_final;
            ++update_count;
        });
    }

    std::unique_ptr<spot::interop::Engine> engine;
    std::unique_ptr<spot::interop::QueryCache> cache;
    std::unique_ptr<spot::services::SearchCoordinator> coordinator;
    std::shared_ptr<LauncherViewModel> view_model;

    std::vector<LauncherItem> latest;
    bool final = false;
    int update_count = 0;
};

class SlowDeepSource final : public spot::services::DeepSearchSource {
  public:
    explicit SlowDeepSource(std::shared_future<void> gate) : gate_(std::move(gate)) {}

    std::string_view Name() const noexcept override {
        return "slow";
    }

    spot_status Search(std::string_view, std::size_t, const spot::interop::CancelSource&,
                       std::vector<spot::services::SearchItem>&) override {
        gate_.wait();
        return SPOT_OK;
    }

  private:
    std::shared_future<void> gate_;
};

} // namespace

TEST_F(LauncherViewModelTest, SortsTheRelevanceShortlistByNameWhenRequested) {
    const char* titles[] = {"Zeta tool", "alpha tool"};
    for (std::size_t i = 0; i < std::size(titles); ++i) {
        spot_item item{};
        item.id = i + 10;
        item.kind = SPOT_ITEM_APP;
        item.title = spot_str_from_cstr(titles[i]);
        item.target = item.title;
        ASSERT_EQ(engine->add(item), SPOT_OK);
    }
    coordinator->SetMaxResults(2);
    coordinator->SetPreferences({.sort_by_name = true});
    view_model->OnQueryChanged(L"tool");
    ASSERT_EQ(latest.size(), 2u);
    EXPECT_EQ(latest[0].title, L"alpha tool");
    EXPECT_EQ(view_model->Snapshot()[1].title, L"Zeta tool");
}

TEST(StringsTest, EveryCoreStatusHasAResourceKey) {
    std::vector<std::wstring_view> keys;
    for (int raw = SPOT_OK; raw <= SPOT_ERR_INTERNAL; ++raw) {
        const auto key = spot::ui::StatusResourceKey(static_cast<spot_status>(raw));
        EXPECT_TRUE(key.starts_with(L"Status."));
        for (const auto previous : keys) {
            EXPECT_NE(previous, key);
        }
        keys.push_back(key);
    }
}

TEST_F(LauncherViewModelTest, QueryPopulatesLocalizedItems) {
    view_model->OnQueryChanged(L"code");

    ASSERT_EQ(update_count, 1);
    ASSERT_EQ(latest.size(), 1u);
    EXPECT_EQ(latest[0].title, L"Visual Studio Code");
    EXPECT_EQ(latest[0].target, L"C:/Tools/Code.exe");
    EXPECT_EQ(latest[0].badge, L"Source.Fast"); /* 未注入资源时的回退值 */
    EXPECT_TRUE(final);
    EXPECT_EQ(view_model->selected_index(), 0);
}

TEST_F(LauncherViewModelTest, ReportsSearchingUntilFinalBatch) {
    auto pool = std::make_shared<spot::interop::ThreadPool>(1, 4);
    spot::services::SearchCoordinator async(*engine, *cache, pool);
    std::promise<void> release;
    async.AddDeepSource(std::make_shared<SlowDeepSource>(release.get_future().share()));

    auto model = LauncherViewModel::Create(async, Strings{});
    std::promise<void> done;
    auto finished = done.get_future();
    model->SetUpdateHandler([&done](const std::vector<LauncherItem>&, bool is_final) {
        if (is_final) {
            done.set_value();
        }
    });

    model->OnQueryChanged(L"code");
    EXPECT_TRUE(model->searching());

    release.set_value();
    ASSERT_EQ(finished.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    EXPECT_FALSE(model->searching());
}

TEST_F(LauncherViewModelTest, NewQueryReplacesPreviousResults) {
    view_model->OnQueryChanged(L"code");
    ASSERT_EQ(latest.size(), 1u);

    view_model->OnQueryChanged(L"zzzz");
    EXPECT_TRUE(latest.empty());
    EXPECT_EQ(view_model->size(), 0u);
}

TEST_F(LauncherViewModelTest, SelectionStaysInsideBounds) {
    view_model->OnQueryChanged(L"code");

    view_model->MoveSelection(5);
    EXPECT_EQ(view_model->selected_index(), 0);

    view_model->MoveSelection(-5);
    EXPECT_EQ(view_model->selected_index(), 0);
}

TEST_F(LauncherViewModelTest, ResetClearsResults) {
    view_model->OnQueryChanged(L"code");
    ASSERT_EQ(view_model->size(), 1u);

    view_model->Reset();
    EXPECT_EQ(view_model->size(), 0u);
}

TEST_F(LauncherViewModelTest, MergedProgressiveBatchesRespectResultLimit) {
    coordinator->SetMaxResults(1);
    spot_cache_hit hit{};
    hit.id = 99;
    hit.kind = SPOT_ITEM_APP;
    hit.title = spot_str_from_cstr("Cached Code");
    hit.target = spot_str_from_cstr("C:/Tools/CachedCode.exe");
    ASSERT_EQ(cache->record("code", hit, 1'700'000'000ull), SPOT_OK);

    view_model->OnQueryChanged(L"code");

    EXPECT_EQ(update_count, 2);
    EXPECT_TRUE(final);
    EXPECT_EQ(latest.size(), 1u);
    EXPECT_EQ(view_model->size(), 1u);
}

TEST_F(LauncherViewModelTest, ResetAndNewInputRejectInFlightBatchWithoutWaitingForLocalization) {
    std::latch converting{1};
    std::binary_semaphore resume{0};
    std::atomic<bool> first{true};
    auto pool = std::make_shared<spot::interop::ThreadPool>(1, 4);
    std::vector<LauncherItem> received;
    int updates = 0;
    std::promise<void> complete;
    {
        spot::services::SearchCoordinator async(*engine, *cache, pool);
        const Strings strings{[&](std::wstring_view key) {
            if (first.exchange(false)) {
                converting.count_down();
                (void)resume.try_acquire_for(std::chrono::seconds(5));
            }
            return std::wstring{key};
        }};
        auto model = LauncherViewModel::Create(async, strings);
        model->SetUpdateHandler([&](const std::vector<LauncherItem>& items, bool is_final) {
            received = items;
            ++updates;
            if (is_final && items.empty()) {
                complete.set_value();
            }
        });
        model->OnQueryChanged(L"code");
        converting.wait();
        /* 旧回调正在做资源查找；Reset/输入必须能推进代次，使它返回后被丢弃。 */
        model->Reset();
        model->OnQueryChanged(L"zzzz");
        resume.release();
        EXPECT_EQ(complete.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);
    }
    EXPECT_EQ(updates, 1);
    EXPECT_TRUE(received.empty());
}

TEST(StringsTest, MissingKeysFallBackToKey) {
    const Strings strings{};
    EXPECT_EQ(strings.Get(L"Launcher.Placeholder"), L"Launcher.Placeholder");
}

TEST(StringsTest, FormatReplacesIndexedPlaceholders) {
    const Strings strings{[](std::wstring_view key) -> std::wstring {
        if (key == L"Result.Summary") {
            return L"找到 {0} 个结果，用时 {1} 毫秒";
        }
        return {};
    }};

    EXPECT_EQ(strings.Format(L"Result.Summary", {L"12", L"35"}), L"找到 12 个结果，用时 35 毫秒");
    EXPECT_EQ(strings.Format(L"Unknown.Key", {}), L"Unknown.Key");
}
