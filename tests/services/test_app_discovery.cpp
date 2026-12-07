#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "spot/services/app_discovery.h"

namespace {

class AppDiscoveryTest : public ::testing::Test {
  protected:
    void SetUp() override {
        std::error_code error;
        root_ = std::filesystem::temp_directory_path(error) / L"spot_app_discovery_test";
        if (error) {
            GTEST_SKIP() << "无法获取临时目录";
        }
        std::filesystem::remove_all(root_, error);
        std::filesystem::create_directories(root_ / L"sub", error);
    }

    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }

    void Touch(const std::filesystem::path& path) const {
        std::ofstream stream{path, std::ios::binary};
        stream << "not a real shortcut";
    }

    std::filesystem::path root_;
};

} // namespace

TEST_F(AppDiscoveryTest, FindsShortcutsRecursively) {
    Touch(root_ / L"Alpha Tool.lnk");
    Touch(root_ / L"sub" / L"Beta.lnk");
    Touch(root_ / L"notes.txt");

    spot::services::AppDiscoveryOptions options;
    options.start_menu_roots = {root_};
    options.scan_app_paths = false;

    const std::vector<spot::services::DiscoveredApp> apps = spot::services::DiscoverInstalledApps(options);

    ASSERT_EQ(apps.size(), 2u);
    EXPECT_EQ(apps[0].title, "Alpha Tool");
    EXPECT_EQ(apps[1].title, "Beta");
    EXPECT_NE(apps[0].target, apps[1].target);
}

TEST_F(AppDiscoveryTest, DeduplicatesSameTargetAcrossRoots) {
    Touch(root_ / L"Alpha Tool.lnk");

    spot::services::AppDiscoveryOptions options;
    options.start_menu_roots = {root_, root_};
    options.scan_app_paths = false;

    const std::vector<spot::services::DiscoveredApp> apps = spot::services::DiscoverInstalledApps(options);
    EXPECT_EQ(apps.size(), 1u);
}

TEST_F(AppDiscoveryTest, MissingRootIsIgnored) {
    spot::services::AppDiscoveryOptions options;
    options.start_menu_roots = {root_ / L"does-not-exist"};
    options.scan_app_paths = false;

    EXPECT_TRUE(spot::services::DiscoverInstalledApps(options).empty());
}

TEST(AppDiscoveryIdTest, StableIdIsDeterministicAndNonZero) {
    const std::uint64_t first = spot::services::StableAppId("C:\\Program Files\\App\\app.exe");
    const std::uint64_t second = spot::services::StableAppId("C:\\Program Files\\App\\app.exe");
    EXPECT_EQ(first, second);
    EXPECT_NE(first, 0u);
    EXPECT_EQ(first, spot::services::StableAppId("c:/program files/APP/app.exe"));
    EXPECT_NE(first, spot::services::StableAppId("C:\\Program Files\\App\\other.exe"));
}
