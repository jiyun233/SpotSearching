#include "spot/search/scorer.h"

static uint32_t match_component(uint16_t quality) {
    uint32_t clamped = quality;

    if (clamped > SPOT_MATCH_QUALITY_MAX) {
        clamped = SPOT_MATCH_QUALITY_MAX;
    }
    return (SPOT_SCORE_WEIGHT_MATCH * clamped) / SPOT_MATCH_QUALITY_MAX;
}

/* 分段衰减而非指数衰减：结果可预测，且不引入浮点误差。 */
static uint32_t recency_component(uint64_t last_used_unix, uint64_t now_unix) {
    uint64_t age_seconds;
    const uint64_t day = 86400u;

    if (last_used_unix == 0) {
        return 0;
    }
    if (now_unix <= last_used_unix) {
        return SPOT_SCORE_WEIGHT_RECENCY;
    }

    age_seconds = now_unix - last_used_unix;
    if (age_seconds <= day) {
        return SPOT_SCORE_WEIGHT_RECENCY;
    }
    if (age_seconds <= 7u * day) {
        return 120u;
    }
    if (age_seconds <= 30u * day) {
        return 80u;
    }
    if (age_seconds <= 90u * day) {
        return 40u;
    }
    if (age_seconds <= 365u * day) {
        return 15u;
    }
    return 0;
}

static uint32_t frequency_component(uint32_t use_count) {
    uint32_t capped = use_count;

    if (capped > SPOT_SCORE_FREQUENCY_SATURATION) {
        capped = SPOT_SCORE_FREQUENCY_SATURATION;
    }
    return (SPOT_SCORE_WEIGHT_FREQUENCY * capped) / SPOT_SCORE_FREQUENCY_SATURATION;
}

static uint32_t source_component(spot_source source) {
    switch (source) {
    case SPOT_SOURCE_CACHE:
        return 30u;
    case SPOT_SOURCE_FAST:
        return 24u;
    case SPOT_SOURCE_INDEX:
        return 15u;
    case SPOT_SOURCE_PLUGIN:
        return 12u;
    case SPOT_SOURCE_WEB:
        return 10u;
    case SPOT_SOURCE_DEEP:
        return 8u;
    default:
        return 0u;
    }
}

uint32_t spot_scorer_score(const spot_score_input* input, uint64_t now_unix) {
    uint32_t score;

    if (input == NULL) {
        return 0;
    }

    score = match_component(input->match_quality);
    score += recency_component(input->last_used_unix, now_unix);
    score += frequency_component(input->use_count);
    score += source_component(input->source);

    if (input->pinned) {
        score += SPOT_SCORE_PINNED_BONUS;
    }
    return score;
}
