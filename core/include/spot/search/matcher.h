#ifndef SPOT_SEARCH_MATCHER_H
#define SPOT_SEARCH_MATCHER_H

#include <stdint.h>

#include "spot/common/status.h"
#include "spot/common/str.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SPOT_MATCH_QUALITY_MAX 1000u

/*
 * L1 匹配规则按置信度从高到低排列，quality 的取值区间必须保持该顺序，
 * 否则评分函数会在不同规则之间产生非单调结果。
 */
typedef enum spot_match_kind {
    SPOT_MATCH_NONE = 0,
    SPOT_MATCH_EXACT = 1,       /* 1000 */
    SPOT_MATCH_PREFIX = 2,      /* 800 - 880 */
    SPOT_MATCH_WORD_PREFIX = 3, /* 700 - 760 */
    SPOT_MATCH_ACRONYM = 4,     /* 600 - 640 */
    SPOT_MATCH_SUBSTRING = 5,   /* 450 - 520 */
    SPOT_MATCH_PINYIN = 6,      /* 420 - 440：汉字全拼/首字母（ASCII 查询） */
    SPOT_MATCH_FUZZY = 7        /* 300 - 400 */
} spot_match_kind;

typedef struct spot_match {
    spot_match_kind kind;
    uint16_t quality;
    uint32_t start;  /* 候选串内的 UTF-8 字节偏移 */
    uint32_t length; /* 命中区域字节长度 */
} spot_match;

/*
 * 用 query 匹配 candidate。
 * 成功返回 SPOT_OK：out->kind == SPOT_MATCH_NONE 表示未命中，否则为最佳命中。
 * out 不可为 NULL；query/candidate 为空时按未命中处理。
 */
spot_status spot_matcher_match(spot_str query, spot_str candidate, spot_match* out);

const char* spot_match_kind_name(spot_match_kind kind);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_SEARCH_MATCHER_H */
