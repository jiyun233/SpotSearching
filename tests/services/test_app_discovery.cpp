#include <gtest/gtest.h>

#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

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

    HRESULT SaveShortcut(const std::filesystem::path& name, const std::filesystem::path& target,
                         const wchar_t* arguments) const {
        Microsoft::WRL::ComPtr<IShellLinkW> link;
        if (const auto created = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
            FAILED(created)) {
            return created;
        }
        Microsoft::WRL::ComPtr<IPersistFile> persist;
        if (FAILED(link.As(&persist)) || FAILED(link->SetPath(target.c_str())) ||
            FAILED(link->SetArguments(arguments))) {
            return E_FAIL;
        }
        return persist->Save((root_ / name).c_str(), TRUE);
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
    options.scan_packaged_apps = false;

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
    options.scan_packaged_apps = false;

    const std::vector<spot::services::DiscoveredApp> apps = spot::services::DiscoverInstalledApps(options);
    EXPECT_EQ(apps.size(), 1u);
}

TEST_F(AppDiscoveryTest, MissingRootIsIgnored) {
    spot::services::AppDiscoveryOptions options;
    options.start_menu_roots = {root_ / L"does-not-exist"};
    options.scan_app_paths = false;
    options.scan_packaged_apps = false;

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

TEST(AppDiscoveryIdTest, PackagedTargetsAreCaseInsensitiveAndDistinct) {
    using spot::services::StableAppId;
    const auto id = StableAppId("shell:AppsFolder\\Vendor.Tool_8wekyb3d8bbwe!Main");
    EXPECT_NE(id, 0u);
    EXPECT_EQ(id, StableAppId("SHELL:appsfolder\\vendor.tool_8WEKYB3D8BBWE!main"));
    EXPECT_NE(id, StableAppId("shell:AppsFolder\\Vendor.Tool_8wekyb3d8bbwe!Editor"));
}

TEST_F(AppDiscoveryTest, DeduplicatesExecutableShortcutsAndKeepsLaunchArguments) {
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ASSERT_TRUE(SUCCEEDED(apartment));
    const auto executable = root_ / L"tool.exe";
    Touch(executable);
    const auto shortcut_a = SaveShortcut(L"Alpha.lnk", executable, L"");
    const auto shortcut_b = SaveShortcut(L"Beta.lnk", executable, L"");
    const auto shortcut_c = SaveShortcut(L"Project.lnk", executable, L"--project one");
    CoUninitialize();
    ASSERT_TRUE(SUCCEEDED(shortcut_a));
    ASSERT_TRUE(SUCCEEDED(shortcut_b));
    ASSERT_TRUE(SUCCEEDED(shortcut_c));

    const auto found = spot::services::DiscoverInstalledApps({{root_}, false, false});
    ASSERT_EQ(found.size(), 2u);
    EXPECT_EQ(found[0].title, "Alpha");
    EXPECT_EQ(found[0].keywords, "Beta");
    EXPECT_EQ(found[1].title, "Project");
}
