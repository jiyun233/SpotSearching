#ifndef SPOT_PLUGIN_PLUGIN_API_H
#define SPOT_PLUGIN_PLUGIN_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * SpotSearching 插件 SDK（纯 C ABI，ABI 版本 1）。
 *
 * 约束：
 *   - 插件只能通过本头文件描述的 C 结构体与函数指针与宿主交互；
 *     不得传递 C++ 对象、STL 容器、异常或内部模块结构体指针；
 *   - 入口符号固定为 spot_plugin_entry(uint32_t host_abi_version)，宿主与插件
 *     双向校验 ABI 版本，不一致直接拒绝加载；
 *   - 插件必须在 metadata 中声明能力位；宿主只授予声明且支持的能力，
 *     未声明的能力调用会被宿主拒绝；
 *   - 字符串均为 UTF-8 且以 '\0' 结尾；搜索结果中的字符串仅在回调期间借用。
 */

#define SPOT_PLUGIN_ABI_VERSION 1u
#define SPOT_PLUGIN_ID_MAX 64
#define SPOT_PLUGIN_NAME_MAX 64
#define SPOT_PLUGIN_VERSION_MAX 32
#define SPOT_PLUGIN_ENTRY_SYMBOL "spot_plugin_entry"

#if defined(SPOT_PLUGIN_BUILD_DLL)
#define SPOT_PLUGIN_API __declspec(dllexport)
#else
#define SPOT_PLUGIN_API
#endif

/* 能力位；插件仅能使用宿主在 host_api.granted_capabilities 中授予的位。 */
typedef enum spot_plugin_capability {
    SPOT_PLUGIN_CAP_NONE = 0,
    SPOT_PLUGIN_CAP_SEARCH_SOURCE = 1u << 0,
    SPOT_PLUGIN_CAP_FILE_TYPE = 1u << 1,
    SPOT_PLUGIN_CAP_COMMAND = 1u << 2,
    SPOT_PLUGIN_CAP_AI_PROVIDER = 1u << 3,
    SPOT_PLUGIN_CAP_UI_EXTENSION = 1u << 4
} spot_plugin_capability;

/* 结果类型数值与宿主 spot_item_kind 对齐。 */
typedef enum spot_plugin_item_kind {
    SPOT_PLUGIN_KIND_UNKNOWN = 0,
    SPOT_PLUGIN_KIND_APP = 1,
    SPOT_PLUGIN_KIND_FILE = 2,
    SPOT_PLUGIN_KIND_FOLDER = 3,
    SPOT_PLUGIN_KIND_COMMAND = 4,
    SPOT_PLUGIN_KIND_WEB = 5,
    SPOT_PLUGIN_KIND_AI = 6
} spot_plugin_item_kind;

typedef enum spot_plugin_log_level {
    SPOT_PLUGIN_LOG_INFO = 0,
    SPOT_PLUGIN_LOG_WARN = 1,
    SPOT_PLUGIN_LOG_ERROR = 2
} spot_plugin_log_level;

/* 插件元数据；宿主只读取前 struct_size 字节。 */
typedef struct spot_plugin_metadata {
    uint32_t struct_size;
    uint32_t abi_version;
    char id[SPOT_PLUGIN_ID_MAX];     /* [A-Za-z0-9._-]，非空且唯一 */
    char name[SPOT_PLUGIN_NAME_MAX]; /* 显示名 */
    char version[SPOT_PLUGIN_VERSION_MAX];
    uint32_t capabilities; /* spot_plugin_capability 位或 */
} spot_plugin_metadata;

typedef struct spot_plugin_search_result {
    const char* title;
    const char* subtitle;
    const char* target; /* 必填：文件路径、URL 或命令目标 */
    uint32_t score;     /* 0..1000，越高越靠前 */
    uint32_t kind;      /* spot_plugin_item_kind */
} spot_plugin_search_result;

typedef struct spot_plugin_host_api {
    uint32_t struct_size;
    uint32_t abi_version;
    void* context;                 /* 宿主上下文，插件不得解引用 */
    uint32_t granted_capabilities; /* 宿主实际授予的能力位 */
    void (*log)(void* context, uint32_t level, const char* message);
    /* 仅在授予 SearchSource 能力时返回 1；超出上限、未授权或非法结果返回 0。 */
    int (*emit_result)(void* context, const spot_plugin_search_result* result);
} spot_plugin_host_api;

typedef struct spot_plugin_export {
    uint32_t struct_size;
    uint32_t abi_version;
    int (*get_metadata)(spot_plugin_metadata* out);
    int (*initialize)(const spot_plugin_host_api* host); /* 0 = 成功 */
    void (*shutdown)(void);
    /* 返回 0 表示完成；结果通过 host->emit_result 上报。 */
    int (*search)(const char* query_utf8, uint32_t max_results, const spot_plugin_host_api* host);
} spot_plugin_export;

/* 插件必须导出该入口；host_abi_version 不匹配时返回 NULL。 */
SPOT_PLUGIN_API const spot_plugin_export* spot_plugin_entry(uint32_t host_abi_version);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_PLUGIN_PLUGIN_API_H */
