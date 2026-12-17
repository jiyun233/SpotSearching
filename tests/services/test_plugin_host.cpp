#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "spot/core/interop.hpp"
#include "spot/platform/file_catalog.h"
#include "spot/platform/utf.h"
#include "spot/services/plugin_host.h"
#include "spot/services/search_coordinator.h"
#include "spot/ui/launcher_view_model.h"

namespace {

using spot::interop::CancelSource;
using spot::services::PluginHost;
using spot::services::PluginSearchSource;
using spot::services::SearchItem;

const std::filesystem::path& BuiltPluginDir() {
    static const std::filesystem::path directory{SPOT_TEST_PLUGIN_DIR};
    return directory;
}

class PluginHostTest : public ::testing::Test {
  protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        root_ = std::filesystem::temp_directory_path() /
                ("spot_plugins_" + std::string(info->test_suite_name()) + "_" + std::string(info->name()));
        std::error_code error;
        std::filesystem::remove_all(root_, error);
        ASSERT_TRUE(std::filesystem::create_directories(root_, error));
        ASSERT_FALSE(error);
    }

    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }

    bool CopyPlugin(const char* built_name, const char* local_name = nullptr) {
        std::error_code error;
        const auto target = root_ / (local_name != nullptr ? local_name : built_name);
        std::filesystem::copy_file(BuiltPluginDir() / built_name, target,
                                   std::filesystem::copy_options::overwrite_existing, error);
        return !error;
    }

    std::string Utf8Root() const {
        return spot::platform::ToUtf8(root_.native());
    }

    std::filesystem::path root_;
};

TEST_F(PluginHostTest, EmptyDirectoryScanIsNoOpAndNeverEnables) {
    auto host = spot::services::CreatePluginHost();
    ASSERT_NE(host, nullptr);

    CancelSource cancel;
    std::vector<SearchItem> out;
    EXPECT_EQ(host->Scan(Utf8Root()), SPOT_OK);
    EXPECT_TRUE(host->Discovered().empty());
    EXPECT_FALSE(host->HasEnabledPlugins());
    EXPECT_EQ(host->Search("anything", 10, cancel, out), SPOT_OK);
    EXPECT_TRUE(out.empty());

    EXPECT_EQ(host->Scan(""), SPOT_OK);
    EXPECT_EQ(host->Scan(spot::platform::ToUtf8((root_ / "missing").native())), SPOT_OK);
    EXPECT_EQ(host->Enable("hello-source"), SPOT_ERR_NOT_FOUND);
    EXPECT_EQ(host->Disable("hello-source"), SPOT_ERR_NOT_FOUND);
    EXPECT_FALSE(host->IsEnabled("hello-source"));
}

TEST_F(PluginHostTest, ScansEnablesSearchesAndDisablesHelloPlugin) {
    ASSERT_TRUE(CopyPlugin("spot_plugin_hello.dll"));
    auto host = spot::services::CreatePluginHost();
    ASSERT_EQ(host->Scan(Utf8Root()), SPOT_OK);

    const auto discovered = host->Discovered();
    ASSERT_EQ(discovered.size(), 1u);
    EXPECT_EQ(discovered[0].id, "hello-source");
    EXPECT_EQ(discovered[0].display_name, "Hello Source");
    EXPECT_EQ(discovered[0].version, "1.0.0");
    EXPECT_EQ(discovered[0].abi_version, spot::services::kPluginAbiVersion);
    EXPECT_EQ(discovered[0].capabilities, 1u << 0);
    EXPECT_FALSE(host->IsEnabled("hello-source"));
    EXPECT_FALSE(host->HasEnabledPlugins());

    const CancelSource cancel;
    std::vector<SearchItem> out;
    ASSERT_EQ(host->Enable("hello-source"), SPOT_OK);
    EXPECT_TRUE(host->IsEnabled("hello-source"));
    EXPECT_TRUE(host->HasEnabledPlugins());
    ASSERT_EQ(host->Search("report", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].source, SPOT_SOURCE_PLUGIN);
    EXPECT_EQ(out[0].kind, SPOT_ITEM_WEB);
    EXPECT_EQ(out[0].title, "Hello: report");
    EXPECT_EQ(out[0].subtitle, "hello-source example plugin");
    EXPECT_EQ(out[0].target, "https://example.com/");
    EXPECT_EQ(out[0].score, 650u);
    EXPECT_EQ(out[0].id, spot::platform::StablePathId("https://example.com/"));

    ASSERT_EQ(host->Disable("hello-source"), SPOT_OK);
    EXPECT_FALSE(host->IsEnabled("hello-source"));
    ASSERT_EQ(host->Search("report", 10, cancel, out), SPOT_OK);
    EXPECT_TRUE(out.empty());

    ASSERT_EQ(host->Enable("hello-source"), SPOT_OK);
    ASSERT_EQ(host->Search("again", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].title, "Hello: again");
}

TEST_F(PluginHostTest, DemoCalculatorEvaluatesExpressions) {
    ASSERT_TRUE(CopyPlugin("spot_plugin_demo_calculator.dll"));
    auto host = spot::services::CreatePluginHost();
    ASSERT_EQ(host->Scan(Utf8Root()), SPOT_OK);

    const auto discovered = host->Discovered();
    ASSERT_EQ(discovered.size(), 1u);
    EXPECT_EQ(discovered[0].id, "demo-calculator");
    EXPECT_EQ(discovered[0].display_name, "演示计算器");
    EXPECT_EQ(discovered[0].capabilities, 1u << 0);
    ASSERT_EQ(host->Enable("demo-calculator"), SPOT_OK);

    const CancelSource cancel;
    std::vector<SearchItem> out;
    ASSERT_EQ(host->Search("= 12*3+5", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].title, "12*3+5 = 41");
    EXPECT_EQ(out[0].subtitle, "演示插件 · 计算器");
    EXPECT_EQ(out[0].target, "calc.exe");
    EXPECT_EQ(out[0].kind, SPOT_ITEM_COMMAND);
    EXPECT_EQ(out[0].source, SPOT_SOURCE_PLUGIN);

    out.clear();
    ASSERT_EQ(host->Search("calc (2+3)*4", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].title, "(2+3)*4 = 20");

    /* 中文输入法的全角数字与运算符同样可用。 */
    out.clear();
    ASSERT_EQ(host->Search("＝ （2＋3）＊4", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].title, "(2+3)*4 = 20");

    out.clear();
    ASSERT_EQ(host->Search("12*3+5", 10, cancel, out), SPOT_OK);
    EXPECT_TRUE(out.empty());
}

TEST_F(PluginHostTest, RejectsAbiMismatchAndBrokenLibraries) {
    ASSERT_TRUE(CopyPlugin("test_plugin_bad_abi.dll"));
    {
        std::ofstream broken(root_ / "broken.dll", std::ios::binary | std::ios::trunc);
        broken << "not a windows dll";
    }
    auto host = spot::services::CreatePluginHost();
    ASSERT_EQ(host->Scan(Utf8Root()), SPOT_OK);
    EXPECT_TRUE(host->Discovered().empty());
    EXPECT_EQ(host->Enable("bad-abi"), SPOT_ERR_NOT_FOUND);
    const CancelSource cancel;
    std::vector<SearchItem> out;
    EXPECT_EQ(host->Search("x", 10, cancel, out), SPOT_OK);
    EXPECT_TRUE(out.empty());
}

TEST_F(PluginHostTest, RejectsUndeclaredCapabilityAndNeverCallsSearch) {
    ASSERT_TRUE(CopyPlugin("test_plugin_no_capability.dll"));
    auto host = spot::services::CreatePluginHost();
    ASSERT_EQ(host->Scan(Utf8Root()), SPOT_OK);

    const auto discovered = host->Discovered();
    ASSERT_EQ(discovered.size(), 1u);
    EXPECT_EQ(discovered[0].id, "no-capability");
    EXPECT_EQ(discovered[0].capabilities, 1u << 1);

    EXPECT_EQ(host->Enable("no-capability"), SPOT_ERR_UNSUPPORTED);
    EXPECT_FALSE(host->IsEnabled("no-capability"));
    EXPECT_FALSE(host->HasEnabledPlugins());

    const CancelSource cancel;
    std::vector<SearchItem> out;
    ASSERT_EQ(host->Search("anything", 10, cancel, out), SPOT_OK);
    EXPECT_TRUE(out.empty());
}

TEST_F(PluginHostTest, IsolatesCrashedPluginAndKeepsOtherPluginsWorking) {
    ASSERT_TRUE(CopyPlugin("test_plugin_crash.dll", "a_crash.dll"));
    ASSERT_TRUE(CopyPlugin("spot_plugin_hello.dll", "b_hello.dll"));
    auto host = spot::services::CreatePluginHost();
    ASSERT_EQ(host->Scan(Utf8Root()), SPOT_OK);
    EXPECT_EQ(host->Discovered().size(), 2u);

    ASSERT_EQ(host->Enable("crash-plugin"), SPOT_OK);
    ASSERT_EQ(host->Enable("hello-source"), SPOT_OK);
    EXPECT_TRUE(host->HasEnabledPlugins());

    const CancelSource cancel;
    std::vector<SearchItem> out;
    ASSERT_EQ(host->Search("boom", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].title, "Hello: boom");
    EXPECT_EQ(out[0].source, SPOT_SOURCE_PLUGIN);
    EXPECT_FALSE(host->IsEnabled("crash-plugin"));
    EXPECT_TRUE(host->IsEnabled("hello-source"));
    EXPECT_EQ(host->Enable("crash-plugin"), SPOT_ERR_IO);

    ASSERT_EQ(host->Search("second", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].title, "Hello: second");
}

TEST_F(PluginHostTest, PluginSearchSourceFeedsCoordinatorAndViewModel) {
    ASSERT_TRUE(CopyPlugin("spot_plugin_hello.dll"));
    auto host = spot::services::CreatePluginHost();
    ASSERT_EQ(host->Scan(Utf8Root()), SPOT_OK);
    ASSERT_EQ(host->Enable("hello-source"), SPOT_OK);

    auto source = std::make_shared<PluginSearchSource>(*host);
    EXPECT_EQ(source->Name(), "plugins");

    spot::interop::Engine engine;
    spot::interop::QueryCache cache(16);
    spot::services::SearchCoordinator coordinator(engine, cache, nullptr);
    coordinator.AddDeepSource(source);
    const auto model = spot::ui::LauncherViewModel::Create(coordinator, {});
    model->OnQueryChanged(L"hello");

    const auto snapshot = model->Snapshot();
    ASSERT_EQ(snapshot.size(), 1u);
    EXPECT_EQ(snapshot[0].title, L"Hello: hello");
    EXPECT_EQ(snapshot[0].source, SPOT_SOURCE_PLUGIN);
    EXPECT_EQ(snapshot[0].badge, L"Source.Plugin");
    EXPECT_EQ(snapshot[0].target, L"https://example.com/");
}

} // namespace
