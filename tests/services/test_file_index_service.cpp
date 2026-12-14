#include <gtest/gtest.h>

#include <chrono>
#include <array>
#include <filesystem>
#include <fstream>
#include <thread>

#include "spot/platform/file_catalog.h"
#include "spot/platform/utf.h"
#include "spot/services/file_index_service.h"

namespace {
using spot::services::FileIndexService;
using namespace std::chrono_literals;

template <typename Predicate> bool Until(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

class FileIndexServiceTest : public testing::Test {
  protected:
    void SetUp() override {
        root = std::filesystem::temp_directory_path() / L"spot_file_service_test";
        std::error_code error;
        std::filesystem::remove_all(root, error);
        std::filesystem::create_directories(root / L"files");
    }
    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    std::filesystem::path root;
};

TEST_F(FileIndexServiceTest, PublishesIsolatedSnapshotsAndTracksFilesystemChanges) {
    {
        std::ofstream file(root / L"files" / L"Annual Report.txt");
        file << "sample";
    }
    std::atomic<std::size_t> notifications{0};
    FileIndexService service({{root / L"files"}, root / L"cache.db", false});
    service.SetChangedHandler([&] {
        EXPECT_TRUE(service.Snapshot());
        notifications.fetch_add(1);
    });
    ASSERT_EQ(service.Start(), SPOT_OK);
    ASSERT_TRUE(Until([&] { return service.generation() > 0; }));
    ASSERT_TRUE(Until([&] { return notifications.load() > 0; }));
    const auto old = service.Snapshot();
    ASSERT_TRUE(old);
    spot::interop::CancelSource cancel;
    std::vector<spot::services::SearchItem> results;
    ASSERT_EQ(service.Search("report annual", 20, cancel, results), SPOT_OK);
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].title, "Annual Report.txt");
    EXPECT_EQ(results[0].id, spot::platform::StablePathId(results[0].target));
    service.Pause();
    EXPECT_EQ(service.State(), "paused");
    std::filesystem::rename(root / L"files" / L"Annual Report.txt", root / L"files" / L"Revised.txt");
    service.Resume();
    ASSERT_TRUE(Until([&] {
        service.Search("revised", 20, cancel, results);
        return results.size() == 1;
    }));
    std::size_t old_count = 0;
    for (const auto& shard : old->shards()) {
        std::array<spot_file_match, 2> old_matches{};
        std::size_t count = 0;
        EXPECT_EQ(shard.index->search("annual", old_matches, count), SPOT_OK);
        old_count += count;
    }
    EXPECT_EQ(old_count, 1u);
    std::filesystem::remove(root / L"files" / L"Revised.txt");
    ASSERT_TRUE(Until([&] {
        service.Search("revised", 20, cancel, results);
        return results.empty();
    }));
    cancel.cancel();
    EXPECT_EQ(service.Search("revised", 20, cancel, results), SPOT_ERR_CANCELLED);
    EXPECT_TRUE(results.empty());
    service.Stop();
}

TEST_F(FileIndexServiceTest, RemovingRootReplacesResultsAndCacheRespectsScope) {
    {
        std::ofstream file(root / L"files" / L"secret.txt");
        file << "sample";
    }
    FileIndexService service({{root / L"files"}, root / L"cache.db", false});
    ASSERT_EQ(service.Start(), SPOT_OK);
    ASSERT_TRUE(Until([&] { return service.generation() > 0; }));
    const auto generation = service.generation();
    ASSERT_EQ(service.UnregisterDirectory(root / L"files"), SPOT_OK);
    ASSERT_TRUE(Until([&] { return service.generation() > generation; }));
    spot::interop::CancelSource cancel;
    std::vector<spot::services::SearchItem> results;
    ASSERT_EQ(service.Search("secret", 20, cancel, results), SPOT_OK);
    EXPECT_TRUE(results.empty());
    service.Stop();
    FileIndexService other({{root / L"missing"}, root / L"cache.db", false});
    ASSERT_EQ(other.Start(), SPOT_OK);
    ASSERT_TRUE(Until([&] { return other.generation() > 0; }));
    ASSERT_EQ(other.Search("secret", 20, cancel, results), SPOT_OK);
    EXPECT_TRUE(results.empty());
    other.Stop();
}

TEST_F(FileIndexServiceTest, ReplacingScopeWhilePausedDropsRemovedResultsImmediately) {
    const auto added = root / L"new";
    std::filesystem::create_directories(added);
    std::ofstream(root / L"files" / L"Former scope.txt") << "old";
    std::ofstream(added / L"New scope.txt") << "new";

    std::atomic<unsigned> notifications{0};
    FileIndexService service({{root / L"files"}, {}, false});
    service.SetChangedHandler([&] { notifications.fetch_add(1); });
    ASSERT_EQ(service.Start(), SPOT_OK);
    ASSERT_TRUE(Until([&] { return notifications.load() == 1; }));
    service.Pause();
    service.SetDirectories({added});
    EXPECT_EQ(service.State(), "paused");
    EXPECT_FALSE(service.Snapshot());
    EXPECT_EQ(notifications.load(), 2u);

    service.Resume();
    spot::interop::CancelSource cancel;
    std::vector<spot::services::SearchItem> results;
    ASSERT_TRUE(
        Until([&] { return service.Search("new scope", 20, cancel, results) == SPOT_OK && results.size() == 1; }));
    ASSERT_EQ(service.Search("former scope", 20, cancel, results), SPOT_OK);
    EXPECT_TRUE(results.empty());
}

TEST_F(FileIndexServiceTest, RebuildsOnlyTheShardWhoseRootChanged) {
    const auto first = root / L"root-a";
    const auto second = root / L"root-b";
    std::filesystem::create_directories(first);
    std::filesystem::create_directories(second);
    std::ofstream(first / L"alpha.txt") << "a";
    std::ofstream(second / L"beta.txt") << "b";
    FileIndexService service({{first, second}, root / L"cache.db", false});
    ASSERT_EQ(service.Start(), SPOT_OK);
    ASSERT_TRUE(Until([&] { return service.generation() > 0; }));
    const auto before = service.Snapshot();
    ASSERT_TRUE(before);
    ASSERT_EQ(before->shards().size(), 2u);
    const std::string first_root = spot::platform::ToUtf8(spot::platform::NormalizeFilePath(first).native());
    const std::string second_root = spot::platform::ToUtf8(spot::platform::NormalizeFilePath(second).native());
    std::shared_ptr<const spot::interop::FileIndex> first_before;
    std::shared_ptr<const spot::interop::FileIndex> second_before;
    for (const auto& shard : before->shards()) {
        if (shard.root == first_root) {
            first_before = shard.index;
        } else if (shard.root == second_root) {
            second_before = shard.index;
        }
    }
    ASSERT_TRUE(first_before);
    ASSERT_TRUE(second_before);

    std::ofstream(second / L"gamma.txt") << "c";
    spot::interop::CancelSource cancel;
    std::vector<spot::services::SearchItem> results;
    ASSERT_TRUE(Until([&] { return service.Search("gamma", 20, cancel, results) == SPOT_OK && results.size() == 1; }));
    const auto after = service.Snapshot();
    ASSERT_TRUE(after);
    ASSERT_EQ(after->shards().size(), 2u);
    for (const auto& shard : after->shards()) {
        if (shard.root == first_root) {
            EXPECT_EQ(shard.index.get(), first_before.get());
        } else if (shard.root == second_root) {
            EXPECT_NE(shard.index.get(), second_before.get());
        }
    }
    service.Stop();
}

TEST_F(FileIndexServiceTest, RejectsCacheContainingExcludedTreeAndAvoidsCacheWriteFeedback) {
    const auto internal = root / L"files" / L"internal";
    const auto cache = internal / L"snapshot.db";
    std::filesystem::create_directories(internal);
    std::ofstream(internal / L"secret.txt") << "internal";
    {
        FileIndexService previous({{root / L"files"}, cache, false});
        ASSERT_EQ(previous.Start(), SPOT_OK);
        ASSERT_TRUE(Until([&] { return std::filesystem::exists(cache); }));
        previous.Stop();
    }
    std::atomic<std::size_t> notifications{0};
    std::atomic<bool> exposed = false;
    FileIndexService service({{root / L"files"}, cache, false, {internal}});
    service.SetChangedHandler([&] {
        spot::interop::CancelSource cancel;
        std::vector<spot::services::SearchItem> results;
        if (service.Search("secret", 20, cancel, results) != SPOT_OK || !results.empty()) {
            exposed.store(true);
        }
        notifications.fetch_add(1);
    });
    ASSERT_EQ(service.Start(), SPOT_OK);
    ASSERT_TRUE(Until([&] { return notifications.load() > 0; }));
    const auto generation = service.generation();
    for (int i = 0; i < 60; ++i) {
        std::this_thread::sleep_for(10ms);
        EXPECT_EQ(service.generation(), generation);
    }
    service.Stop();
    EXPECT_FALSE(exposed.load());
    EXPECT_EQ(notifications.load(), 1u);
}
} // namespace
