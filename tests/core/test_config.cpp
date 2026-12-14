#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <string>

#include "spot/config/config.h"

namespace {

const char* kTestFile = "spot_config_test.json";

void WriteRaw(const char* path, const std::string& content) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << content;
}

} // namespace

class ConfigTest : public ::testing::Test {
  protected:
    void SetUp() override {
        config = spot_config_create_default();
        ASSERT_NE(config, nullptr);
        std::remove(kTestFile);
    }

    void TearDown() override {
        spot_config_destroy(config);
        std::remove(kTestFile);
    }

    spot_config* config = nullptr;
};

TEST_F(ConfigTest, DefaultsMatchDocumentedValues) {
    EXPECT_STREQ(config->language, "system");
    EXPECT_STREQ(config->theme, "system");
    EXPECT_STREQ(config->hotkey, "Ctrl+Alt+Space");
    EXPECT_EQ(config->max_results, 20);
    EXPECT_EQ(config->search_apps, 1);
    EXPECT_EQ(config->search_files, 1);
    EXPECT_EQ(config->sort_by_name, 0);
    EXPECT_EQ(config->reduce_motion, 0);
    EXPECT_EQ(config->enable_windows_search, 1);
    EXPECT_EQ(config->enable_file_index, 1);
    EXPECT_EQ(config->ai_enabled, 0);
    EXPECT_EQ(config->index_dir_count, 0u);
}

TEST_F(ConfigTest, SaveThenLoadRoundTrips) {
    config->max_results = 42;
    config->search_apps = 0;
    config->search_files = 0;
    config->sort_by_name = 1;
    config->reduce_motion = 1;
    config->ai_enabled = 0;
    config->log_level = SPOT_LOG_LEVEL_DEBUG;
    ASSERT_EQ(spot_config_add_index_dir(config, spot_str_from_cstr("D:/Work")), SPOT_OK);
    ASSERT_EQ(spot_config_add_index_dir(config, spot_str_from_cstr("D:/Notes")), SPOT_OK);

    ASSERT_EQ(spot_config_save_json(config, kTestFile), SPOT_OK);

    spot_config* loaded = spot_config_create_default();
    ASSERT_NE(loaded, nullptr);
    ASSERT_EQ(spot_config_load_json(loaded, kTestFile), SPOT_OK);

    EXPECT_EQ(loaded->max_results, 42);
    EXPECT_EQ(loaded->search_apps, 0);
    EXPECT_EQ(loaded->search_files, 0);
    EXPECT_EQ(loaded->sort_by_name, 1);
    EXPECT_EQ(loaded->reduce_motion, 1);
    EXPECT_EQ(loaded->log_level, SPOT_LOG_LEVEL_DEBUG);
    ASSERT_EQ(loaded->index_dir_count, 2u);
    EXPECT_STREQ(loaded->index_dirs[0], "D:/Work");
    EXPECT_STREQ(loaded->index_dirs[1], "D:/Notes");

    spot_config_destroy(loaded);
}

TEST_F(ConfigTest, MissingFileReportsNotFoundAndKeepsDefaults) {
    EXPECT_EQ(spot_config_load_json(config, "spot_config_does_not_exist.json"), SPOT_ERR_NOT_FOUND);
    EXPECT_EQ(config->max_results, 20);
}

TEST_F(ConfigTest, InvalidJsonReportsParseError) {
    WriteRaw(kTestFile, "{ \"language\": ");
    EXPECT_EQ(spot_config_load_json(config, kTestFile), SPOT_ERR_PARSE);
    EXPECT_STREQ(config->language, "system");
}

TEST_F(ConfigTest, NonObjectRootIsRejected) {
    WriteRaw(kTestFile, "[1, 2, 3]");
    EXPECT_EQ(spot_config_load_json(config, kTestFile), SPOT_ERR_PARSE);
}

TEST_F(ConfigTest, OutOfRangeValuesAreClamped) {
    WriteRaw(kTestFile,
             R"({
                "search": { "maxResults": 999 },
                "logging": { "level": 99 },
                "index": { "directories": ["D:/A"] }
             })");

    ASSERT_EQ(spot_config_load_json(config, kTestFile), SPOT_OK);
    EXPECT_EQ(config->max_results, 200);
    EXPECT_EQ(config->log_level, SPOT_LOG_LEVEL_CRITICAL);
    ASSERT_EQ(config->index_dir_count, 1u);

    spot_config* reloaded = spot_config_create_default();
    ASSERT_NE(reloaded, nullptr);
    WriteRaw(kTestFile, R"({ "search": { "maxResults": 0 } })");
    ASSERT_EQ(spot_config_load_json(reloaded, kTestFile), SPOT_OK);
    EXPECT_EQ(reloaded->max_results, 1);
    spot_config_destroy(reloaded);
}

TEST_F(ConfigTest, DuplicateIndexDirectoryIsRejected) {
    ASSERT_EQ(spot_config_add_index_dir(config, spot_str_from_cstr("D:/Work")), SPOT_OK);
    EXPECT_EQ(spot_config_add_index_dir(config, spot_str_from_cstr("D:/Work")), SPOT_ERR_ALREADY_EXISTS);
    EXPECT_EQ(spot_config_add_index_dir(config, spot_str_from_cstr("d:/work")), SPOT_ERR_ALREADY_EXISTS);
    EXPECT_EQ(config->index_dir_count, 1u);
}

TEST_F(ConfigTest, RemoveIndexDirectoryWorks) {
    ASSERT_EQ(spot_config_add_index_dir(config, spot_str_from_cstr("D:/Work")), SPOT_OK);
    ASSERT_EQ(spot_config_add_index_dir(config, spot_str_from_cstr("D:/Notes")), SPOT_OK);

    EXPECT_EQ(spot_config_remove_index_dir(config, spot_str_from_cstr("D:/Work")), SPOT_OK);
    EXPECT_EQ(config->index_dir_count, 1u);
    EXPECT_EQ(spot_config_remove_index_dir(config, spot_str_from_cstr("D:/Work")), SPOT_ERR_NOT_FOUND);
}

TEST_F(ConfigTest, RejectsInvalidArguments) {
    EXPECT_EQ(spot_config_add_index_dir(config, spot_str_empty()), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_config_load_json(nullptr, kTestFile), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_config_save_json(config, nullptr), SPOT_ERR_INVALID_ARGUMENT);
}
