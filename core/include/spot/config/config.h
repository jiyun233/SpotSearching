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
#define SPOT_CONFIG_CANDIDATES_MIN 20
#define SPOT_CONFIG_CANDIDATES_MAX 1000
#define SPOT_CONFIG_CANDIDATES_DEFAULT 200

/*
 * 外部 LLM 提供商。请求格式用固定 ASCII 标记：
 *   "openai"    OpenAI 兼容 /chat/completions
 *   "anthropic" Anthropic Messages /messages
 *   "gemini"    Google Gemini models/{model}:generateContent
 *   "ollama"    Ollama /api/chat
 * 密钥不落配置，只保存凭据管理器中的目标名（见 boundaries.md 第 7 节）。
 */
typedef struct spot_llm_provider {
    char id[SPOT_CONFIG_KEY_MAX];
    char name[SPOT_CONFIG_KEY_MAX];
    char format[SPOT_CONFIG_KEY_MAX];
    char base_url[SPOT_CONFIG_URL_MAX];
    char model[SPOT_CONFIG_KEY_MAX];
    char credential_target[SPOT_CONFIG_KEY_MAX];
    int builtin;
} spot_llm_provider;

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

    /* 大模型语义搜索：默认关闭；上传索引元数据需用户显式授权。 */
    int ai_semantic_enabled;
    int ai_upload_consent;
    int ai_context_candidates; /* 本地预筛候选上限，SPOT_CONFIG_CANDIDATES_MIN..MAX */
    int ai_context_apps;       /* 上下文是否包含应用列表 */
    char ai_active_provider[SPOT_CONFIG_KEY_MAX];
    int ai_builtin_seeded; /* 内置服务商预设是否已写入，避免删除后再次自动补齐 */

    char** index_dirs; /* 由本对象持有 */
    size_t index_dir_count;

    spot_llm_provider* ai_providers; /* 由本对象持有 */
    size_t ai_provider_count;

    /*
     * F25 文件内容向量索引：默认关闭。
     * ai_content_dirs 是显式授权目录：只有这些目录下的文本内容会被提取并
     * 发送给所选服务商的 Embedding 接口；目录为空时不会读取任何文件内容。
     */
    int ai_embeddings_enabled;
    char ai_embedding_model[SPOT_CONFIG_KEY_MAX];
    char** ai_content_dirs; /* 由本对象持有 */
    size_t ai_content_dir_count;

    /* F26 网络搜索：默认关闭；开启后启动器搜索才会请求网络搜索源。 */
    int ai_web_search_enabled;
    int ai_web_search_summary; /* 是否允许用当前 AI 服务商为网络结果生成摘要 */

    /* F27 插件：已启用的插件 id 列表；默认空（所有插件默认不启用）。 */
    char** plugin_enabled_ids; /* 由本对象持有 */
    size_t plugin_enabled_count;

    /*
     * F28 更新：默认开启检查，但清单地址为空时不发起任何网络请求。
     * channel 只用于过滤清单里的发布通道（"stable" / "beta"）。
     */
    int update_enabled;
    char update_channel[SPOT_CONFIG_KEY_MAX];
    char update_manifest_url[SPOT_CONFIG_URL_MAX];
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

/* 已存在同 id 时整体替换并返回 SPOT_OK；id 为空返回 SPOT_ERR_INVALID_ARGUMENT。 */
spot_status spot_config_add_llm_provider(spot_config* config, const spot_llm_provider* provider);
spot_status spot_config_remove_llm_provider(spot_config* config, spot_str id);
spot_llm_provider* spot_config_find_llm_provider(spot_config* config, spot_str id);
const spot_llm_provider* spot_config_find_llm_provider_const(const spot_config* config, spot_str id);
void spot_config_clear_llm_providers(spot_config* config);

spot_status spot_config_add_ai_content_dir(spot_config* config, spot_str dir);
spot_status spot_config_remove_ai_content_dir(spot_config* config, spot_str dir);
int spot_config_has_ai_content_dir(const spot_config* config, spot_str dir);
void spot_config_clear_ai_content_dirs(spot_config* config);

spot_status spot_config_add_enabled_plugin(spot_config* config, spot_str id);
spot_status spot_config_remove_enabled_plugin(spot_config* config, spot_str id);
int spot_config_has_enabled_plugin(const spot_config* config, spot_str id);
void spot_config_clear_enabled_plugins(spot_config* config);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_CONFIG_CONFIG_H */
