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
    FileIndexService service({{root / L"files"}, root / L"cache.db", false});
    ASSERT_EQ(service.Start(), SPOT_OK);
    ASSERT_TRUE(Until([&] { return service.generation() > 0; }));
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
    std::array<spot_file_match, 2> old_matches{};
    std::size_t count = 0;
    EXPECT_EQ(old->search("annual", old_matches, count), SPOT_OK);
    EXPECT_EQ(count, 1u);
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
} // namespace
