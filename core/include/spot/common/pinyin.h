#ifndef SPOT_COMMON_PINYIN_H
#define SPOT_COMMON_PINYIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 汉字拼音数据（由 Unicode Unihan kMandarin 生成）：
 *   - 覆盖 CJK 统一表意文字（U+4E00..U+9FFF）与扩展 A（U+3400..U+4DBF）；
 *   - 音节为 ASCII 小写、已去声调，ü 统一记为 v（如 绿 -> "lv"）；
 *   - 常见多音字提供次读音（最多两个读音）。
 */
const char* spot_pinyin_syllable(uint32_t cp);
const char* spot_pinyin_secondary(uint32_t cp);
/* 写入最多 2 个读音（主读音在前），返回实际个数；非汉字返回 0。 */
size_t spot_pinyin_readings(uint32_t cp, const char* out[2]);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_COMMON_PINYIN_H */
