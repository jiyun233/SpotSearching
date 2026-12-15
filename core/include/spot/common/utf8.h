#ifndef SPOT_COMMON_UTF8_H
#define SPOT_COMMON_UTF8_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * core 内部只处理 UTF-8 码点层面的操作，不做任何依赖系统区域设置的转换。
 * 大小写折叠使用内置 Unicode 简单折叠表（不依赖区域设置）；排序/重音归一等
 * 仍由 platform 层在写入索引前完成。
 */

typedef struct spot_rune {
    uint32_t cp; /* 解码失败时为 0xFFFD */
    size_t size; /* 消耗的字节数，至少 1 */
} spot_rune;

spot_rune spot_utf8_decode(const char* data, size_t len);

size_t spot_utf8_codepoint_count(const char* data, size_t len);

/*
 * Unicode 简单大小写折叠（1:1，Unicode CaseFolding.txt 的 C/S 状态）：
 * 拉丁重音/希腊/西里尔等大小写统一折叠，ß 等多码点展开不做。
 */
uint32_t spot_utf8_fold_case(uint32_t cp);

/* 单词分隔符：ASCII 非字母数字，以及常见 CJK 标点/空白。 */
int spot_utf8_is_separator(uint32_t cp);

int spot_utf8_is_ascii_alnum(uint32_t cp);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_COMMON_UTF8_H */
