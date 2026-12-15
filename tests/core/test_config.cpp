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
    EXPECT_EQ(config->ai_builtin_seeded, 0);
    EXPECT_EQ(config->ai_embeddings_enabled, 0);
    EXPECT_STREQ(config->ai_embedding_model, "text-embedding-3-small");
    EXPECT_EQ(config->ai_content_dir_count, 0u);
    EXPECT_EQ(config->ai_web_search_enabled, 0);
    EXPECT_EQ(config->ai_web_search_summary, 1);
    EXPECT_EQ(config->plugin_enabled_count, 0u);
    EXPECT_EQ(config->index_dir_count, 0u);
}

TEST_F(ConfigTest, PluginEnabledListRoundTripAndRules) {
    EXPECT_EQ(spot_config_add_enabled_plugin(config, spot_str_from_cstr("hello-source")), SPOT_OK);
    EXPECT_EQ(spot_config_add_enabled_plugin(config, spot_str_from_cstr("HELLO-SOURCE")), SPOT_ERR_ALREADY_EXISTS);
    EXPECT_EQ(spot_config_add_enabled_plugin(config, spot_str_empty()), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_TRUE(spot_config_has_enabled_plugin(config, spot_str_from_cstr("Hello-Source")));
    ASSERT_EQ(spot_config_add_index_dir(config, spot_str_from_cstr("D:/Work")), SPOT_OK);
    ASSERT_EQ(spot_config_save_json(config, kTestFile), SPOT_OK);

    spot_config* loaded = spot_config_create_default();
    ASSERT_NE(loaded, nullptr);
    ASSERT_EQ(spot_config_load_json(loaded, kTestFile), SPOT_OK);
    ASSERT_EQ(loaded->plugin_enabled_count, 1u);
    EXPECT_STREQ(loaded->plugin_enabled_ids[0], "hello-source");
    EXPECT_EQ(spot_config_remove_enabled_plugin(loaded, spot_str_from_cstr("hello-source")), SPOT_OK);
    EXPECT_EQ(loaded->plugin_enabled_count, 0u);
    EXPECT_EQ(spot_config_remove_enabled_plugin(loaded, spot_str_from_cstr("hello-source")), SPOT_ERR_NOT_FOUND);
    spot_config_destroy(loaded);
}

TEST_F(ConfigTest, WebSearchSettingsRoundTrip) {
    config->ai_web_search_enabled = 1;
    config->ai_web_search_summary = 0;
    ASSERT_EQ(spot_config_save_json(config, kTestFile), SPOT_OK);

    spot_config* loaded = spot_config_create_default();
    ASSERT_NE(loaded, nullptr);
    ASSERT_EQ(spot_config_load_json(loaded, kTestFile), SPOT_OK);
    EXPECT_EQ(loaded->ai_web_search_enabled, 1);
    EXPECT_EQ(loaded->ai_web_search_summary, 0);
    spot_config_destroy(loaded);
}

TEST_F(ConfigTest, UpdateSettingsRoundTrip) {
    config->update_enabled = 0;
    std::snprintf(config->update_channel, sizeof(config->update_channel), "%s", "beta");
    std::snprintf(config->update_manifest_url, sizeof(config->update_manifest_url), "%s",
                  "https://example.com/spotsearching/latest.json");
    ASSERT_EQ(spot_config_save_json(config, kTestFile), SPOT_OK);

    spot_config* loaded = spot_config_create_default();
    ASSERT_NE(loaded, nullptr);
    ASSERT_EQ(spot_config_load_json(loaded, kTestFile), SPOT_OK);
    EXPECT_EQ(loaded->update_enabled, 0);
    EXPECT_STREQ(loaded->update_channel, "beta");
    EXPECT_STREQ(loaded->update_manifest_url, "https://example.com/spotsearching/latest.json");
    spot_config_destroy(loaded);
}

TEST_F(ConfigTest, ContentIndexSettingsRoundTripAndDirectoryRules) {
    config->ai_embeddings_enabled = 1;
    std::snprintf(config->ai_embedding_model, sizeof(config->ai_embedding_model), "%s", "custom-embed");
    ASSERT_EQ(spot_config_add_ai_content_dir(config, spot_str_from_cstr("D:/Docs")), SPOT_OK);
    ASSERT_EQ(spot_config_add_ai_content_dir(config, spot_str_from_cstr("D:/Notes")), SPOT_OK);
    EXPECT_EQ(spot_config_add_ai_content_dir(config, spot_str_from_cstr("d:/docs")), SPOT_ERR_ALREADY_EXISTS);
    EXPECT_EQ(spot_config_add_ai_content_dir(config, spot_str_empty()), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_TRUE(spot_config_has_ai_content_dir(config, spot_str_from_cstr("d:/DOCS")));
    ASSERT_EQ(spot_config_save_json(config, kTestFile), SPOT_OK);

    spot_config* loaded = spot_config_create_default();
    ASSERT_NE(loaded, nullptr);
    ASSERT_EQ(spot_config_load_json(loaded, kTestFile), SPOT_OK);
    EXPECT_EQ(loaded->ai_embeddings_enabled, 1);
    EXPECT_STREQ(loaded->ai_embedding_model, "custom-embed");
    ASSERT_EQ(loaded->ai_content_dir_count, 2u);
    EXPECT_STREQ(loaded->ai_content_dirs[0], "D:/Docs");
    EXPECT_STREQ(loaded->ai_content_dirs[1], "D:/Notes");
    EXPECT_EQ(spot_config_remove_ai_content_dir(loaded, spot_str_from_cstr("D:/Docs")), SPOT_OK);
    EXPECT_EQ(loaded->ai_content_dir_count, 1u);
    EXPECT_FALSE(spot_config_has_ai_content_dir(loaded, spot_str_from_cstr("D:/Docs")));
    EXPECT_EQ(spot_config_remove_ai_content_dir(loaded, spot_str_from_cstr("D:/Docs")), SPOT_ERR_NOT_FOUND);
    spot_config_clear_ai_content_dirs(loaded);
    EXPECT_EQ(loaded->ai_content_dir_count, 0u);
    spot_config_destroy(loaded);
}

TEST_F(ConfigTest, LegacyConfigWithoutContentIndexDefaultsOff) {
    WriteRaw(kTestFile, R"({ "ai": { "providers": [] } })");
    ASSERT_EQ(spot_config_load_json(config, kTestFile), SPOT_OK);
    EXPECT_EQ(config->ai_embeddings_enabled, 0);
    EXPECT_STREQ(config->ai_embedding_model, "text-embedding-3-small");
    EXPECT_EQ(config->ai_content_dir_count, 0u);
    EXPECT_EQ(config->ai_web_search_enabled, 0);
    EXPECT_EQ(config->ai_web_search_summary, 1);
    EXPECT_EQ(config->plugin_enabled_count, 0u);
    EXPECT_EQ(config->update_enabled, 1);
    EXPECT_STREQ(config->update_channel, "stable");
    EXPECT_STREQ(config->update_manifest_url, "");
}

TEST_F(ConfigTest, BuiltinSeededFlagRoundTripsAndDefaultsFalseWhenAbsent) {
    config->ai_builtin_seeded = 1;
    ASSERT_EQ(spot_config_save_json(config, kTestFile), SPOT_OK);

    spot_config* loaded = spot_config_create_default();
    ASSERT_NE(loaded, nullptr);
    ASSERT_EQ(spot_config_load_json(loaded, kTestFile), SPOT_OK);
    EXPECT_EQ(loaded->ai_builtin_seeded, 1);
    spot_config_destroy(loaded);

    /* 旧版配置没有该字段时保持默认 false，以便上层触发一次内置预设补齐。 */
    WriteRaw(kTestFile, R"({ "ai": { "activeProvider": "openai" } })");
    spot_config* legacy = spot_config_create_default();
    ASSERT_NE(legacy, nullptr);
    ASSERT_EQ(spot_config_load_json(legacy, kTestFile), SPOT_OK);
    EXPECT_EQ(legacy->ai_builtin_seeded, 0);
    spot_config_destroy(legacy);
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
