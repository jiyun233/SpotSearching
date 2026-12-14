#ifndef SPOT_CONFIG_CONFIG_H
#define SPOT_CONFIG_CONFIG_H

#include <stddef.h>

#include "spot/common/log.h"
#include "spot/common/status.h"
#include "spot/common/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 配置模型只保存可序列化的原始值，不保存任何用户可见文案。
 * 枚举型字段统一用固定 ASCII 标记（"system" / "dark" ...），由 UI 层翻译。
 */
#define SPOT_CONFIG_LANG_MAX 16
#define SPOT_CONFIG_KEY_MAX 64
#define SPOT_CONFIG_URL_MAX 512
#define SPOT_CONFIG_HOTKEY_MAX 64
#define SPOT_CONFIG_PATH_MAX 1024

typedef struct spot_config {
    char language[SPOT_CONFIG_LANG_MAX]; /* "system" | "en-US" | "zh-CN" */
    char theme[SPOT_CONFIG_KEY_MAX];     /* "system" | "light" | "dark" */
    char hotkey[SPOT_CONFIG_HOTKEY_MAX]; /* 形如 "Alt+Space" */
    int max_results;                     /* 1..200 */
    int search_apps;                     /* include discovered applications */
    int search_files;                    /* include indexed files and folders */
    int sort_by_name;                    /* display the relevance shortlist by name */
    int reduce_motion;
    int enable_windows_search;
    int enable_file_index;
    int log_level; /* spot_log_level */
    int ai_enabled;
    char ai_provider[SPOT_CONFIG_KEY_MAX];
    char ai_base_url[SPOT_CONFIG_URL_MAX];
    char ai_model[SPOT_CONFIG_KEY_MAX];

    char** index_dirs; /* 由本对象持有 */
    size_t index_dir_count;
} spot_config;

spot_config* spot_config_create_default(void);
void spot_config_destroy(spot_config* config);

/*
 * 文件不存在时返回 SPOT_ERR_NOT_FOUND 且对象保持默认值；
 * JSON 结构非法返回 SPOT_ERR_PARSE；未知字段忽略以便向前兼容。
 * 路径为 UTF-8。
 */
spot_status spot_config_load_json(spot_config* config, const char* utf8_path);
spot_status spot_config_save_json(const spot_config* config, const char* utf8_path);

spot_status spot_config_add_index_dir(spot_config* config, spot_str dir);
spot_status spot_config_remove_index_dir(spot_config* config, spot_str dir);
int spot_config_has_index_dir(const spot_config* config, spot_str dir);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_CONFIG_CONFIG_H */
