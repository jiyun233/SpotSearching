#include <windows.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "spot/services/configuration_manager.h"
#include "spot/services/llm_provider_catalog.h"

class ConfigurationManagerTest : public ::testing::Test {
  protected:
    void SetUp() override {
        directory_ = std::filesystem::path{"spot_configuration_manager"} /
                     testing::UnitTest::GetInstance()->current_test_info()->name();
        std::filesystem::remove_all(directory_);
        ASSERT_TRUE(std::filesystem::create_directories(directory_));
        file_ = directory_ / "settings.json";
    }

    void TearDown() override {
        std::filesystem::remove_all(directory_);
    }

    std::filesystem::path directory_;
    std::filesystem::path file_;
};

TEST_F(ConfigurationManagerTest, LoadWritesDefaultsWhenFileMissing) {
    spot::services::ConfigurationManager manager{file_};

    EXPECT_EQ(manager.Load(), SPOT_OK);
    EXPECT_TRUE(std::filesystem::exists(file_));
    EXPECT_EQ(manager.config().max_results, 20);
    /* 首次启动即写入内置服务商，并持久化标记避免删除后再次补齐。 */
    EXPECT_EQ(manager.config().ai_builtin_seeded, 1);
    EXPECT_EQ(manager.config().ai_provider_count, spot::services::BuiltinLlmPresets().size());
    ASSERT_TRUE(std::filesystem::exists(file_));
}

TEST_F(ConfigurationManagerTest, SeedsBuiltinProvidersForLegacyConfigOnce) {
    {
        std::ofstream legacy(file_, std::ios::binary | std::ios::trunc);
        legacy << R"({ "search": { "maxResults": 15 }, "ai": { "providers": [] } })";
    }

    {
        spot::services::ConfigurationManager manager{file_};
        ASSERT_EQ(manager.Load(), SPOT_OK);
        EXPECT_EQ(manager.config().max_results, 15);
        EXPECT_EQ(manager.config().ai_builtin_seeded, 1);
        EXPECT_EQ(manager.config().ai_provider_count, spot::services::BuiltinLlmPresets().size());

        /* 用户删除全部服务商后保存，不应在下次启动被重新补回。 */
        spot_config_clear_llm_providers(&manager.config());
        ASSERT_EQ(manager.Save(), SPOT_OK);
    }

    spot::services::ConfigurationManager reloaded{file_};
    ASSERT_EQ(reloaded.Load(), SPOT_OK);
    EXPECT_EQ(reloaded.config().ai_provider_count, 0u);
    EXPECT_EQ(reloaded.config().ai_builtin_seeded, 1);
}

TEST_F(ConfigurationManagerTest, SaveThenReloadKeepsValues) {
    {
        spot::services::ConfigurationManager manager{file_};
        ASSERT_EQ(manager.Load(), SPOT_OK);
        manager.config().max_results = 33;
        ASSERT_EQ(spot_config_add_index_dir(&manager.config(), spot_str_from_cstr("D:/Work")), SPOT_OK);
        ASSERT_EQ(manager.Save(), SPOT_OK);
    }

    spot::services::ConfigurationManager reloaded{file_};
    ASSERT_EQ(reloaded.Load(), SPOT_OK);
    EXPECT_EQ(reloaded.config().max_results, 33);
    ASSERT_EQ(reloaded.config().index_dir_count, 1u);
    EXPECT_STREQ(reloaded.config().index_dirs[0], "D:/Work");
}

TEST_F(ConfigurationManagerTest, InvalidFileKeepsDefaultsAndReportsError) {
    {
        std::ofstream broken(file_, std::ios::binary | std::ios::trunc);
        broken << "{ broken";
    }

    spot::services::ConfigurationManager manager{file_};
    EXPECT_EQ(manager.Load(), SPOT_ERR_PARSE);
    EXPECT_EQ(manager.config().max_results, 20);
}

TEST_F(ConfigurationManagerTest, FailedReplacementPreservesSettingsAndCleansStagingFile) {
    spot::services::ConfigurationManager manager{file_};
    manager.config().max_results = 37;
    ASSERT_EQ(manager.Save(), SPOT_OK);

    const HANDLE locked = CreateFileW(file_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(locked, INVALID_HANDLE_VALUE);
    manager.config().max_results = 91;
    EXPECT_EQ(manager.Save(), SPOT_ERR_IO);
    ASSERT_NE(CloseHandle(locked), FALSE);

    spot::services::ConfigurationManager reloaded{file_};
    ASSERT_EQ(reloaded.Load(), SPOT_OK);
    EXPECT_EQ(reloaded.config().max_results, 37);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator{directory_}, std::filesystem::directory_iterator{}), 1);
}

TEST_F(ConfigurationManagerTest, ReloadPicksUpExternalChangesWithoutRestart) {
    spot::services::ConfigurationManager manager{file_};
    ASSERT_EQ(manager.Load(), SPOT_OK);
    manager.config().max_results = 20;
    ASSERT_EQ(manager.Save(), SPOT_OK);

    {
        spot::services::ConfigurationManager external{file_};
        ASSERT_EQ(external.Load(), SPOT_OK);
        external.config().max_results = 64;
        external.config().enable_windows_search = 0;
        ASSERT_EQ(external.Save(), SPOT_OK);
    }

    EXPECT_EQ(manager.config().max_results, 20);
    ASSERT_EQ(manager.Reload(), SPOT_OK);
    EXPECT_EQ(manager.config().max_results, 64);
    EXPECT_EQ(manager.config().enable_windows_search, 0);
}

TEST_F(ConfigurationManagerTest, ReloadKeepsCurrentConfigurationWhenFileIsBroken) {
    spot::services::ConfigurationManager manager{file_};
    ASSERT_EQ(manager.Load(), SPOT_OK);
    manager.config().max_results = 42;
    ASSERT_EQ(manager.Save(), SPOT_OK);

    {
        std::ofstream broken(file_, std::ios::binary | std::ios::trunc);
        broken << "{ broken";
    }

    EXPECT_EQ(manager.Reload(), SPOT_ERR_PARSE);
    EXPECT_EQ(manager.config().max_results, 42);
}
