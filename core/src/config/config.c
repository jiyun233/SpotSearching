#include "spot/config/config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spot/common/log.h"
#include "yyjson.h"

#if defined(_WIN32)
#include <windows.h>
#endif

static void copy_text(char* dest, size_t capacity, const char* source) {
    size_t length;

    if (dest == NULL || capacity == 0) {
        return;
    }
    if (source == NULL) {
        dest[0] = '\0';
        return;
    }
    length = strlen(source);
    if (length >= capacity) {
        length = capacity - 1;
    }
    memcpy(dest, source, length);
    dest[length] = '\0';
}

static FILE* open_utf8(const char* utf8_path, const wchar_t* wide_mode, const char* narrow_mode) {
#if defined(_WIN32)
    wchar_t wide_path[SPOT_CONFIG_PATH_MAX * 2];
    int written;
    FILE* file = NULL;
    (void)narrow_mode;
    written =
        MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, wide_path, (int)(sizeof(wide_path) / sizeof(wide_path[0])));
    if (written <= 0) {
        return NULL;
    }
    if (_wfopen_s(&file, wide_path, wide_mode) != 0) {
        return NULL;
    }
    return file;
#else
    (void)wide_mode;
    return fopen(utf8_path, narrow_mode);
#endif
}

static char* read_file(const char* utf8_path, size_t* out_size) {
    FILE* file;
    long length;
    char* buffer;
    size_t read_size;

    *out_size = 0;
    file = open_utf8(utf8_path, L"rb", "rb");
    if (file == NULL) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    length = ftell(file);
    if (length < 0) {
        fclose(file);
        return NULL;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }

    buffer = (char*)malloc((size_t)length + 1);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    read_size = fread(buffer, 1, (size_t)length, file);
    fclose(file);
    buffer[read_size] = '\0';
    *out_size = read_size;
    return buffer;
}

spot_config* spot_config_create_default(void) {
    spot_config* config = (spot_config*)calloc(1, sizeof(spot_config));

    if (config == NULL) {
        return NULL;
    }
    copy_text(config->language, sizeof(config->language), "system");
    copy_text(config->theme, sizeof(config->theme), "system");
    copy_text(config->hotkey, sizeof(config->hotkey), "Ctrl+Alt+Space");
    config->max_results = 20;
    config->search_apps = 1;
    config->search_files = 1;
    config->enable_windows_search = 1;
    config->enable_file_index = 1;
    config->log_level = SPOT_LOG_LEVEL_INFO;
    config->ai_enabled = 0;
    config->ai_semantic_enabled = 0;
    config->ai_upload_consent = 0;
    config->ai_context_candidates = SPOT_CONFIG_CANDIDATES_DEFAULT;
    config->ai_context_apps = 1;
    config->ai_builtin_seeded = 0;
    copy_text(config->ai_embedding_model, sizeof(config->ai_embedding_model), "text-embedding-3-small");
    config->ai_embeddings_enabled = 0;
    config->ai_web_search_enabled = 0;
    config->ai_web_search_summary = 1;
    config->index_dirs = NULL;
    config->index_dir_count = 0;
    config->ai_providers = NULL;
    config->ai_provider_count = 0;
    config->ai_content_dirs = NULL;
    config->ai_content_dir_count = 0;
    config->plugin_enabled_ids = NULL;
    config->plugin_enabled_count = 0;
    config->update_enabled = 1;
    copy_text(config->update_channel, sizeof(config->update_channel), "stable");
    return config;
}

void spot_config_clear_llm_providers(spot_config* config) {
    if (config == NULL) {
        return;
    }
    free(config->ai_providers);
    config->ai_providers = NULL;
    config->ai_provider_count = 0;
}

void spot_config_clear_ai_content_dirs(spot_config* config) {
    size_t i;

    if (config == NULL) {
        return;
    }
    for (i = 0; i < config->ai_content_dir_count; ++i) {
        free(config->ai_content_dirs[i]);
    }
    free(config->ai_content_dirs);
    config->ai_content_dirs = NULL;
    config->ai_content_dir_count = 0;
}

int spot_config_has_enabled_plugin(const spot_config* config, spot_str id) {
    size_t i;

    if (config == NULL) {
        return 0;
    }
    for (i = 0; i < config->plugin_enabled_count; ++i) {
        if (spot_str_eq_ascii_ci(spot_str_from_cstr(config->plugin_enabled_ids[i]), id)) {
            return 1;
        }
    }
    return 0;
}

spot_status spot_config_add_enabled_plugin(spot_config* config, spot_str id) {
    char** grown;
    char* copy;

    if (config == NULL || spot_str_is_empty(id)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (spot_config_has_enabled_plugin(config, id)) {
        return SPOT_ERR_ALREADY_EXISTS;
    }
    grown = (char**)realloc(config->plugin_enabled_ids, (config->plugin_enabled_count + 1) * sizeof(char*));
    if (grown == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    config->plugin_enabled_ids = grown;
    copy = spot_str_dup(id);
    if (copy == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    config->plugin_enabled_ids[config->plugin_enabled_count] = copy;
    ++config->plugin_enabled_count;
    return SPOT_OK;
}

spot_status spot_config_remove_enabled_plugin(spot_config* config, spot_str id) {
    size_t i;

    if (config == NULL || spot_str_is_empty(id)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < config->plugin_enabled_count; ++i) {
        if (spot_str_eq_ascii_ci(spot_str_from_cstr(config->plugin_enabled_ids[i]), id)) {
            size_t last = config->plugin_enabled_count - 1;
            free(config->plugin_enabled_ids[i]);
            config->plugin_enabled_ids[i] = config->plugin_enabled_ids[last];
            config->plugin_enabled_ids[last] = NULL;
            --config->plugin_enabled_count;
            return SPOT_OK;
        }
    }
    return SPOT_ERR_NOT_FOUND;
}

void spot_config_clear_enabled_plugins(spot_config* config) {
    size_t i;

    if (config == NULL) {
        return;
    }
    for (i = 0; i < config->plugin_enabled_count; ++i) {
        free(config->plugin_enabled_ids[i]);
    }
    free(config->plugin_enabled_ids);
    config->plugin_enabled_ids = NULL;
    config->plugin_enabled_count = 0;
}

void spot_config_destroy(spot_config* config) {
    size_t i;

    if (config == NULL) {
        return;
    }
    for (i = 0; i < config->index_dir_count; ++i) {
        free(config->index_dirs[i]);
    }
    free(config->index_dirs);
    spot_config_clear_ai_content_dirs(config);
    spot_config_clear_enabled_plugins(config);
    spot_config_clear_llm_providers(config);
    free(config);
}

const spot_llm_provider* spot_config_find_llm_provider_const(const spot_config* config, spot_str id) {
    size_t i;

    if (config == NULL || spot_str_is_empty(id)) {
        return NULL;
    }
    for (i = 0; i < config->ai_provider_count; ++i) {
        if (spot_str_eq_ascii_ci(spot_str_from_cstr(config->ai_providers[i].id), id)) {
            return &config->ai_providers[i];
        }
    }
    return NULL;
}

spot_llm_provider* spot_config_find_llm_provider(spot_config* config, spot_str id) {
    return (spot_llm_provider*)spot_config_find_llm_provider_const(config, id);
}

spot_status spot_config_add_llm_provider(spot_config* config, const spot_llm_provider* provider) {
    spot_llm_provider* existing;
    spot_llm_provider* grown;

    if (config == NULL || provider == NULL || provider->id[0] == '\0') {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    existing = spot_config_find_llm_provider(config, spot_str_from_cstr(provider->id));
    if (existing != NULL) {
        *existing = *provider;
        return SPOT_OK;
    }

    grown =
        (spot_llm_provider*)realloc(config->ai_providers, (config->ai_provider_count + 1) * sizeof(spot_llm_provider));
    if (grown == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    config->ai_providers = grown;
    config->ai_providers[config->ai_provider_count] = *provider;
    ++config->ai_provider_count;
    return SPOT_OK;
}

spot_status spot_config_remove_llm_provider(spot_config* config, spot_str id) {
    size_t i;

    if (config == NULL || spot_str_is_empty(id)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < config->ai_provider_count; ++i) {
        if (spot_str_eq_ascii_ci(spot_str_from_cstr(config->ai_providers[i].id), id)) {
            config->ai_providers[i] = config->ai_providers[config->ai_provider_count - 1];
            --config->ai_provider_count;
            if (config->ai_provider_count == 0) {
                spot_config_clear_llm_providers(config);
            }
            return SPOT_OK;
        }
    }
    return SPOT_ERR_NOT_FOUND;
}

int spot_config_has_index_dir(const spot_config* config, spot_str dir) {
    size_t i;

    if (config == NULL) {
        return 0;
    }
    for (i = 0; i < config->index_dir_count; ++i) {
        if (spot_str_eq_ascii_ci(spot_str_from_cstr(config->index_dirs[i]), dir)) {
            return 1;
        }
    }
    return 0;
}

spot_status spot_config_add_index_dir(spot_config* config, spot_str dir) {
    char** grown;
    char* copy;

    if (config == NULL || spot_str_is_empty(dir)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (spot_config_has_index_dir(config, dir)) {
        return SPOT_ERR_ALREADY_EXISTS;
    }

    grown = (char**)realloc(config->index_dirs, (config->index_dir_count + 1) * sizeof(char*));
    if (grown == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    config->index_dirs = grown;

    copy = spot_str_dup(dir);
    if (copy == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    config->index_dirs[config->index_dir_count] = copy;
    ++config->index_dir_count;
    return SPOT_OK;
}

spot_status spot_config_remove_index_dir(spot_config* config, spot_str dir) {
    size_t i;

    if (config == NULL || spot_str_is_empty(dir)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < config->index_dir_count; ++i) {
        if (spot_str_eq_ascii_ci(spot_str_from_cstr(config->index_dirs[i]), dir)) {
            size_t last = config->index_dir_count - 1;
            free(config->index_dirs[i]);
            config->index_dirs[i] = config->index_dirs[last];
            config->index_dirs[last] = NULL;
            --config->index_dir_count;
            return SPOT_OK;
        }
    }
    return SPOT_ERR_NOT_FOUND;
}

int spot_config_has_ai_content_dir(const spot_config* config, spot_str dir) {
    size_t i;

    if (config == NULL) {
        return 0;
    }
    for (i = 0; i < config->ai_content_dir_count; ++i) {
        if (spot_str_eq_ascii_ci(spot_str_from_cstr(config->ai_content_dirs[i]), dir)) {
            return 1;
        }
    }
    return 0;
}

spot_status spot_config_add_ai_content_dir(spot_config* config, spot_str dir) {
    char** grown;
    char* copy;

    if (config == NULL || spot_str_is_empty(dir)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (spot_config_has_ai_content_dir(config, dir)) {
        return SPOT_ERR_ALREADY_EXISTS;
    }

    grown = (char**)realloc(config->ai_content_dirs, (config->ai_content_dir_count + 1) * sizeof(char*));
    if (grown == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    config->ai_content_dirs = grown;

    copy = spot_str_dup(dir);
    if (copy == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    config->ai_content_dirs[config->ai_content_dir_count] = copy;
    ++config->ai_content_dir_count;
    return SPOT_OK;
}

spot_status spot_config_remove_ai_content_dir(spot_config* config, spot_str dir) {
    size_t i;

    if (config == NULL || spot_str_is_empty(dir)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < config->ai_content_dir_count; ++i) {
        if (spot_str_eq_ascii_ci(spot_str_from_cstr(config->ai_content_dirs[i]), dir)) {
            size_t last = config->ai_content_dir_count - 1;
            free(config->ai_content_dirs[i]);
            config->ai_content_dirs[i] = config->ai_content_dirs[last];
            config->ai_content_dirs[last] = NULL;
            --config->ai_content_dir_count;
            return SPOT_OK;
        }
    }
    return SPOT_ERR_NOT_FOUND;
}

static int json_int_or(yyjson_val* object, const char* key, int fallback) {
    yyjson_val* value = yyjson_obj_get(object, key);

    if (value == NULL || !yyjson_is_num(value)) {
        return fallback;
    }
    return (int)yyjson_get_sint(value);
}

static int json_bool_or(yyjson_val* object, const char* key, int fallback) {
    yyjson_val* value = yyjson_obj_get(object, key);

    if (value == NULL || !yyjson_is_bool(value)) {
        return fallback;
    }
    return yyjson_get_bool(value) ? 1 : 0;
}

static void json_copy_str(yyjson_val* object, const char* key, char* dest, size_t capacity) {
    yyjson_val* value = yyjson_obj_get(object, key);

    if (value == NULL || !yyjson_is_str(value)) {
        return;
    }
    copy_text(dest, capacity, yyjson_get_str(value));
}

spot_status spot_config_load_json(spot_config* config, const char* utf8_path) {
    char* buffer;
    size_t size;
    yyjson_doc* doc;
    yyjson_val* root;
    yyjson_val* node;
    yyjson_val* dirs;
    size_t max;
    yyjson_val* value;

    if (config == NULL || utf8_path == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    buffer = read_file(utf8_path, &size);
    if (buffer == NULL) {
        return SPOT_ERR_NOT_FOUND;
    }

    doc = yyjson_read(buffer, size, 0);
    free(buffer);
    if (doc == NULL) {
        return SPOT_ERR_PARSE;
    }

    root = yyjson_doc_get_root(doc);
    if (root == NULL || !yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return SPOT_ERR_PARSE;
    }

    json_copy_str(root, "language", config->language, sizeof(config->language));
    json_copy_str(root, "theme", config->theme, sizeof(config->theme));
    json_copy_str(root, "hotkey", config->hotkey, sizeof(config->hotkey));

    config->reduce_motion = json_bool_or(root, "reduceMotion", config->reduce_motion);
    node = yyjson_obj_get(root, "search");
    if (node != NULL && yyjson_is_obj(node)) {
        config->max_results = json_int_or(node, "maxResults", config->max_results);
        config->search_apps = json_bool_or(node, "applications", config->search_apps);
        config->search_files = json_bool_or(node, "files", config->search_files);
        config->sort_by_name = json_bool_or(node, "sortByName", config->sort_by_name);
    }

    node = yyjson_obj_get(root, "index");
    if (node != NULL && yyjson_is_obj(node)) {
        config->enable_windows_search = json_bool_or(node, "enableWindowsSearch", config->enable_windows_search);
        config->enable_file_index = json_bool_or(node, "enableFileIndex", config->enable_file_index);
        dirs = yyjson_obj_get(node, "directories");
        if (dirs != NULL && yyjson_is_arr(dirs)) {
            yyjson_arr_iter iter = yyjson_arr_iter_with(dirs);
            while ((value = yyjson_arr_iter_next(&iter)) != NULL) {
                if (yyjson_is_str(value)) {
                    spot_config_add_index_dir(config, spot_str_from_cstr(yyjson_get_str(value)));
                }
            }
        }
    }

    node = yyjson_obj_get(root, "logging");
    if (node != NULL && yyjson_is_obj(node)) {
        config->log_level = json_int_or(node, "level", config->log_level);
    }

    node = yyjson_obj_get(root, "ai");
    if (node != NULL && yyjson_is_obj(node)) {
        yyjson_val* semantic;
        yyjson_val* providers;
        yyjson_val* content;

        config->ai_enabled = json_bool_or(node, "enabled", config->ai_enabled);
        json_copy_str(node, "provider", config->ai_provider, sizeof(config->ai_provider));
        json_copy_str(node, "baseUrl", config->ai_base_url, sizeof(config->ai_base_url));
        json_copy_str(node, "model", config->ai_model, sizeof(config->ai_model));
        json_copy_str(node, "activeProvider", config->ai_active_provider, sizeof(config->ai_active_provider));
        config->ai_builtin_seeded = json_bool_or(node, "builtinSeeded", config->ai_builtin_seeded);

        semantic = yyjson_obj_get(node, "semanticSearch");
        if (semantic != NULL && yyjson_is_obj(semantic)) {
            config->ai_semantic_enabled = json_bool_or(semantic, "enabled", config->ai_semantic_enabled);
            config->ai_upload_consent = json_bool_or(semantic, "uploadConsent", config->ai_upload_consent);
            config->ai_context_candidates = json_int_or(semantic, "candidates", config->ai_context_candidates);
            config->ai_context_apps = json_bool_or(semantic, "includeApps", config->ai_context_apps);
        }

        content = yyjson_obj_get(node, "contentIndex");
        if (content != NULL && yyjson_is_obj(content)) {
            yyjson_val* dirs_val = yyjson_obj_get(content, "directories");

            config->ai_embeddings_enabled = json_bool_or(content, "enabled", config->ai_embeddings_enabled);
            json_copy_str(content, "model", config->ai_embedding_model, sizeof(config->ai_embedding_model));
            if (dirs_val != NULL && yyjson_is_arr(dirs_val)) {
                yyjson_arr_iter dir_iter = yyjson_arr_iter_with(dirs_val);
                while ((value = yyjson_arr_iter_next(&dir_iter)) != NULL) {
                    if (yyjson_is_str(value)) {
                        spot_config_add_ai_content_dir(config, spot_str_from_cstr(yyjson_get_str(value)));
                    }
                }
            }
        }

        {
            yyjson_val* web_search = yyjson_obj_get(node, "webSearch");
            if (web_search != NULL && yyjson_is_obj(web_search)) {
                config->ai_web_search_enabled = json_bool_or(web_search, "enabled", config->ai_web_search_enabled);
                config->ai_web_search_summary = json_bool_or(web_search, "summary", config->ai_web_search_summary);
            }
        }

        providers = yyjson_obj_get(node, "providers");
        if (providers != NULL && yyjson_is_arr(providers)) {
            yyjson_arr_iter iter = yyjson_arr_iter_with(providers);
            while ((value = yyjson_arr_iter_next(&iter)) != NULL) {
                spot_llm_provider provider;

                if (!yyjson_is_obj(value)) {
                    continue;
                }
                memset(&provider, 0, sizeof(provider));
                json_copy_str(value, "id", provider.id, sizeof(provider.id));
                if (provider.id[0] == '\0') {
                    continue;
                }
                json_copy_str(value, "name", provider.name, sizeof(provider.name));
                json_copy_str(value, "format", provider.format, sizeof(provider.format));
                json_copy_str(value, "baseUrl", provider.base_url, sizeof(provider.base_url));
                json_copy_str(value, "model", provider.model, sizeof(provider.model));
                json_copy_str(value, "credentialTarget", provider.credential_target,
                              sizeof(provider.credential_target));
                provider.builtin = json_bool_or(value, "builtin", 0);
                spot_config_add_llm_provider(config, &provider);
            }
        }
    }

    node = yyjson_obj_get(root, "plugins");
    if (node != NULL && yyjson_is_obj(node)) {
        yyjson_val* enabled = yyjson_obj_get(node, "enabled");
        if (enabled != NULL && yyjson_is_arr(enabled)) {
            yyjson_arr_iter plugin_iter = yyjson_arr_iter_with(enabled);
            while ((value = yyjson_arr_iter_next(&plugin_iter)) != NULL) {
                if (yyjson_is_str(value)) {
                    spot_config_add_enabled_plugin(config, spot_str_from_cstr(yyjson_get_str(value)));
                }
            }
        }
    }

    node = yyjson_obj_get(root, "updates");
    if (node != NULL && yyjson_is_obj(node)) {
        config->update_enabled = json_bool_or(node, "enabled", config->update_enabled);
        json_copy_str(node, "channel", config->update_channel, sizeof(config->update_channel));
        json_copy_str(node, "manifestUrl", config->update_manifest_url, sizeof(config->update_manifest_url));
    }

    yyjson_doc_free(doc);

    /* 字段越界一律钳制，避免损坏的配置文件让 UI 出现异常状态。 */
    max = (config->max_results < 1) ? 1u : (config->max_results > 200 ? 200u : (size_t)config->max_results);
    config->max_results = (int)max;
    if (config->log_level < SPOT_LOG_LEVEL_TRACE) {
        config->log_level = SPOT_LOG_LEVEL_TRACE;
    }
    if (config->log_level > SPOT_LOG_LEVEL_CRITICAL) {
        config->log_level = SPOT_LOG_LEVEL_CRITICAL;
    }
    config->ai_enabled = config->ai_enabled ? 1 : 0;
    config->ai_semantic_enabled = config->ai_semantic_enabled ? 1 : 0;
    config->ai_upload_consent = config->ai_upload_consent ? 1 : 0;
    config->ai_builtin_seeded = config->ai_builtin_seeded ? 1 : 0;
    config->ai_embeddings_enabled = config->ai_embeddings_enabled ? 1 : 0;
    config->ai_web_search_enabled = config->ai_web_search_enabled ? 1 : 0;
    config->ai_web_search_summary = config->ai_web_search_summary ? 1 : 0;
    config->ai_context_apps = config->ai_context_apps ? 1 : 0;
    if (config->ai_context_candidates < SPOT_CONFIG_CANDIDATES_MIN) {
        config->ai_context_candidates = SPOT_CONFIG_CANDIDATES_MIN;
    }
    if (config->ai_context_candidates > SPOT_CONFIG_CANDIDATES_MAX) {
        config->ai_context_candidates = SPOT_CONFIG_CANDIDATES_MAX;
    }
    config->enable_windows_search = config->enable_windows_search ? 1 : 0;
    config->enable_file_index = config->enable_file_index ? 1 : 0;
    config->update_enabled = config->update_enabled ? 1 : 0;

    return SPOT_OK;
}

spot_status spot_config_save_json(const spot_config* config, const char* utf8_path) {
    yyjson_mut_doc* doc;
    yyjson_mut_val* root;
    yyjson_mut_val* search;
    yyjson_mut_val* index_node;
    yyjson_mut_val* dirs;
    yyjson_mut_val* logging;
    yyjson_mut_val* ai;
    char* json;
    size_t json_length = 0;
    yyjson_write_err write_error;
    FILE* file;
    size_t i;
    spot_status status = SPOT_OK;

    if (config == NULL || utf8_path == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    doc = yyjson_mut_doc_new(NULL);
    if (doc == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    root = yyjson_mut_obj(doc);
    if (root == NULL) {
        yyjson_mut_doc_free(doc);
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_int(doc, root, "schema", 1);
    yyjson_mut_obj_add_bool(doc, root, "reduceMotion", config->reduce_motion != 0);
    yyjson_mut_obj_add_str(doc, root, "language", config->language);
    yyjson_mut_obj_add_str(doc, root, "theme", config->theme);
    yyjson_mut_obj_add_str(doc, root, "hotkey", config->hotkey);

    search = yyjson_mut_obj_add_obj(doc, root, "search");
    yyjson_mut_obj_add_int(doc, search, "maxResults", config->max_results);
    yyjson_mut_obj_add_bool(doc, search, "applications", config->search_apps != 0);
    yyjson_mut_obj_add_bool(doc, search, "files", config->search_files != 0);
    yyjson_mut_obj_add_bool(doc, search, "sortByName", config->sort_by_name != 0);

    index_node = yyjson_mut_obj_add_obj(doc, root, "index");
    yyjson_mut_obj_add_bool(doc, index_node, "enableWindowsSearch", config->enable_windows_search != 0);
    yyjson_mut_obj_add_bool(doc, index_node, "enableFileIndex", config->enable_file_index != 0);
    dirs = yyjson_mut_obj_add_arr(doc, index_node, "directories");
    for (i = 0; i < config->index_dir_count; ++i) {
        yyjson_mut_arr_add_str(doc, dirs, config->index_dirs[i]);
    }

    logging = yyjson_mut_obj_add_obj(doc, root, "logging");
    yyjson_mut_obj_add_int(doc, logging, "level", config->log_level);

    ai = yyjson_mut_obj_add_obj(doc, root, "ai");
    yyjson_mut_obj_add_bool(doc, ai, "enabled", config->ai_enabled != 0);
    yyjson_mut_obj_add_str(doc, ai, "provider", config->ai_provider);
    yyjson_mut_obj_add_str(doc, ai, "baseUrl", config->ai_base_url);
    yyjson_mut_obj_add_str(doc, ai, "model", config->ai_model);
    yyjson_mut_obj_add_str(doc, ai, "activeProvider", config->ai_active_provider);
    yyjson_mut_obj_add_bool(doc, ai, "builtinSeeded", config->ai_builtin_seeded != 0);

    {
        yyjson_mut_val* semantic = yyjson_mut_obj_add_obj(doc, ai, "semanticSearch");
        yyjson_mut_val* content = yyjson_mut_obj_add_obj(doc, ai, "contentIndex");
        yyjson_mut_val* content_dirs = yyjson_mut_obj_add_arr(doc, content, "directories");
        yyjson_mut_val* providers = yyjson_mut_obj_add_arr(doc, ai, "providers");

        yyjson_mut_obj_add_bool(doc, semantic, "enabled", config->ai_semantic_enabled != 0);
        yyjson_mut_obj_add_bool(doc, semantic, "uploadConsent", config->ai_upload_consent != 0);
        yyjson_mut_obj_add_int(doc, semantic, "candidates", config->ai_context_candidates);
        yyjson_mut_obj_add_bool(doc, semantic, "includeApps", config->ai_context_apps != 0);

        yyjson_mut_obj_add_bool(doc, content, "enabled", config->ai_embeddings_enabled != 0);
        yyjson_mut_obj_add_str(doc, content, "model", config->ai_embedding_model);
        for (i = 0; i < config->ai_content_dir_count; ++i) {
            yyjson_mut_arr_add_str(doc, content_dirs, config->ai_content_dirs[i]);
        }
        {
            yyjson_mut_val* web_search = yyjson_mut_obj_add_obj(doc, ai, "webSearch");

            yyjson_mut_obj_add_bool(doc, web_search, "enabled", config->ai_web_search_enabled != 0);
            yyjson_mut_obj_add_bool(doc, web_search, "summary", config->ai_web_search_summary != 0);
        }

        for (i = 0; i < config->ai_provider_count; ++i) {
            const spot_llm_provider* provider = &config->ai_providers[i];
            yyjson_mut_val* item = yyjson_mut_obj(doc);

            if (item == NULL || !yyjson_mut_arr_append(providers, item)) {
                continue;
            }
            yyjson_mut_obj_add_str(doc, item, "id", provider->id);
            yyjson_mut_obj_add_str(doc, item, "name", provider->name);
            yyjson_mut_obj_add_str(doc, item, "format", provider->format);
            yyjson_mut_obj_add_str(doc, item, "baseUrl", provider->base_url);
            yyjson_mut_obj_add_str(doc, item, "model", provider->model);
            yyjson_mut_obj_add_str(doc, item, "credentialTarget", provider->credential_target);
            yyjson_mut_obj_add_bool(doc, item, "builtin", provider->builtin != 0);
        }
    }

    {
        yyjson_mut_val* plugins = yyjson_mut_obj_add_obj(doc, root, "plugins");
        yyjson_mut_val* enabled = yyjson_mut_obj_add_arr(doc, plugins, "enabled");
        for (i = 0; i < config->plugin_enabled_count; ++i) {
            yyjson_mut_arr_add_str(doc, enabled, config->plugin_enabled_ids[i]);
        }
    }

    {
        yyjson_mut_val* updates = yyjson_mut_obj_add_obj(doc, root, "updates");
        yyjson_mut_obj_add_bool(doc, updates, "enabled", config->update_enabled != 0);
        yyjson_mut_obj_add_str(doc, updates, "channel", config->update_channel);
        yyjson_mut_obj_add_str(doc, updates, "manifestUrl", config->update_manifest_url);
    }

    memset(&write_error, 0, sizeof(write_error));
    json = yyjson_mut_write_opts(doc, YYJSON_WRITE_PRETTY, NULL, &json_length, &write_error);
    yyjson_mut_doc_free(doc);
    if (json == NULL) {
        return SPOT_ERR_INTERNAL;
    }

    file = open_utf8(utf8_path, L"wb", "wb");
    if (file == NULL) {
        free(json);
        return SPOT_ERR_IO;
    }
    if (fwrite(json, 1, json_length, file) != json_length) {
        status = SPOT_ERR_IO;
    }
    if (fclose(file) != 0) {
        status = SPOT_ERR_IO;
    }
    free(json);
    return status;
}
