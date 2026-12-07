#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "spot/services/configuration_manager.h"

namespace {

const char* kTestFile = "spot_config_manager_test.json";

} // namespace

class ConfigurationManagerTest : public ::testing::Test {
  protected:
    void SetUp() override {
        std::filesystem::remove(kTestFile);
    }

    void TearDown() override {
        std::filesystem::remove(kTestFile);
    }
};

TEST_F(ConfigurationManagerTest, LoadWritesDefaultsWhenFileMissing) {
    spot::services::ConfigurationManager manager{kTestFile};

    EXPECT_EQ(manager.Load(), SPOT_OK);
    EXPECT_TRUE(std::filesystem::exists(kTestFile));
    EXPECT_EQ(manager.config().max_results, 20);
}

TEST_F(ConfigurationManagerTest, SaveThenReloadKeepsValues) {
    {
        spot::services::ConfigurationManager manager{kTestFile};
        ASSERT_EQ(manager.Load(), SPOT_OK);
        manager.config().max_results = 33;
        ASSERT_EQ(spot_config_add_index_dir(&manager.config(), spot_str_from_cstr("D:/Work")), SPOT_OK);
        ASSERT_EQ(manager.Save(), SPOT_OK);
    }

    spot::services::ConfigurationManager reloaded{kTestFile};
    ASSERT_EQ(reloaded.Load(), SPOT_OK);
    EXPECT_EQ(reloaded.config().max_results, 33);
    ASSERT_EQ(reloaded.config().index_dir_count, 1u);
    EXPECT_STREQ(reloaded.config().index_dirs[0], "D:/Work");
}

TEST_F(ConfigurationManagerTest, InvalidFileKeepsDefaultsAndReportsError) {
    {
        std::ofstream broken(kTestFile, std::ios::binary | std::ios::trunc);
        broken << "{ broken";
    }

    spot::services::ConfigurationManager manager{kTestFile};
    EXPECT_EQ(manager.Load(), SPOT_ERR_PARSE);
    EXPECT_EQ(manager.config().max_results, 20);
}
