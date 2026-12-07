#ifndef SPOT_SEARCH_SCORER_H
#define SPOT_SEARCH_SCORER_H

#include <stdint.h>

#include "spot/search/result.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 评分权重是产品参数，集中在此处，避免散落在引擎实现中。
 * 非 pinned 条目总分上限 = 700 + 150 + 120 + 30 = 1000；
 * pinned 额外加 1100，确保任何 pinned 条目都排在非 pinned 之前。
 */
#define SPOT_SCORE_WEIGHT_MATCH 700u
#define SPOT_SCORE_WEIGHT_RECENCY 150u
#define SPOT_SCORE_WEIGHT_FREQUENCY 120u
#define SPOT_SCORE_WEIGHT_SOURCE 30u
#define SPOT_SCORE_PINNED_BONUS 1100u

/* 使用频次在此值处饱和，避免历史极高频条目永久压制新结果。 */
#define SPOT_SCORE_FREQUENCY_SATURATION 50u

typedef struct spot_score_input {
    uint16_t match_quality;   /* 0..SPOT_MATCH_QUALITY_MAX */
    uint32_t use_count;
    uint64_t last_used_unix;  /* 0 表示从未使用 */
    spot_source source;
    int pinned;
} spot_score_input;

/*
 * now_unix 由调用方注入，保证排序可重现、便于测试。
 * 返回 0 时表示无法计算（input 为 NULL）。
 */
uint32_t spot_scorer_score(const spot_score_input *input, uint64_t now_unix);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_SEARCH_SCORER_H */
