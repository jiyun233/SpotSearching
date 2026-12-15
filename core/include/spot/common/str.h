#ifndef SPOT_COMMON_STR_H
#define SPOT_COMMON_STR_H

#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * spot_str 是 core 输出的唯一字符串形态：UTF-8、不持有所有权、不保证以 '\0' 结尾。
 * 所有权方永远是产出者（引擎条目 / 缓存 / 配置对象），调用方不得 free。
 */
typedef struct spot_str {
    const char* data;
    size_t len;
} spot_str;

static inline spot_str spot_str_empty(void) {
    spot_str s;
    s.data = NULL;
    s.len = 0;
    return s;
}

static inline spot_str spot_str_from(const char* data, size_t len) {
    spot_str s;
    s.data = data;
    s.len = (data != NULL) ? len : 0;
    return s;
}

static inline spot_str spot_str_from_cstr(const char* cstr) {
    spot_str s;
    s.data = cstr;
    s.len = (cstr != NULL) ? strlen(cstr) : 0;
    return s;
}

static inline int spot_str_is_empty(spot_str s) {
    return s.data == NULL || s.len == 0;
}

/* 仅用于字符串字面量；不要在运行期字符串上使用。 */
#define SPOT_STR_LITERAL(literal) spot_str_from((literal), sizeof(literal) - 1)

/* 大小写敏感的逐字节比较。 */
int spot_str_eq(spot_str a, spot_str b);

/* ASCII 大小写不敏感比较（仅折叠 A-Z）；Unicode 折叠由 core 匹配器负责。 */
int spot_str_eq_ascii_ci(spot_str a, spot_str b);

/* djb2 变体，键做 ASCII 折叠，用于缓存/索引哈希表。 */
size_t spot_str_hash_ascii_ci(spot_str s);

/* malloc 一份以 '\0' 结尾的副本；失败返回 NULL。调用方负责 free。 */
char* spot_str_dup(spot_str s);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_COMMON_STR_H */
