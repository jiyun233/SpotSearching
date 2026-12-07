#include "spot/search/matcher.h"
#include "matcher_internal.h"

#include "spot/common/utf8.h"
#include <string.h>

/*
 * 匹配质量分带（必须单调，见 matcher.h）：
 *   EXACT        1000
 *   PREFIX       760..880
 *   WORD_PREFIX  700..750
 *   ACRONYM      600..640
 *   SUBSTRING    450..520
 *   FUZZY        300..400
 * 所有比较均在字节层完成，但只在 UTF-8 码点边界上起跳，
 * 因此不会把查询切进某个多字节字符的中间。
 */

static int starts_with_at(spot_str candidate, size_t offset, spot_str query) {
    if (offset > candidate.len || query.len > candidate.len - offset) {
        return 0;
    }
    return spot_str_eq_ascii_ci(spot_str_from(candidate.data + offset, query.len), query);
}

static int is_word_start_at(spot_str candidate, size_t offset) {
    size_t prev;
    spot_rune rune;

    if (offset == 0) {
        return 1;
    }
    prev = offset - 1;
    while (prev > 0 && ((unsigned char)candidate.data[prev] & 0xC0u) == 0x80u) {
        --prev;
    }
    rune = spot_utf8_decode(candidate.data + prev, offset - prev);
    return spot_utf8_is_separator(rune.cp);
}

static uint32_t query_cp_at(spot_str query, size_t index) {
    size_t offset = 0;
    size_t seen = 0;

    while (offset < query.len) {
        spot_rune rune = spot_utf8_decode(query.data + offset, query.len - offset);
        if (seen == index) {
            return rune.cp;
        }
        ++seen;
        offset += rune.size;
    }
    return 0;
}

/* 取候选串中首个「单词前缀」命中的字节偏移；未命中返回 0。 */
static int find_word_prefix(spot_str candidate, spot_str query, size_t* out_offset) {
    size_t offset = 0;

    while (offset < candidate.len) {
        spot_rune rune = spot_utf8_decode(candidate.data + offset, candidate.len - offset);
        offset += rune.size;
        if (offset >= candidate.len) {
            break;
        }
        if (!is_word_start_at(candidate, offset)) {
            continue;
        }
        if (starts_with_at(candidate, offset, query)) {
            *out_offset = offset;
            return 1;
        }
    }
    return 0;
}

/* 首字母匹配，例如 "vsc" → "Visual Studio Code"。要求从第一个单词起匹配。 */
static int match_acronym(spot_str query, spot_str candidate, size_t query_cp_count, spot_match* out) {
    size_t offset = 0;
    size_t matched = 0;
    size_t first_byte = 0;
    size_t last_byte_end = 0;
    size_t skipped = 0;
    int first_word = 1;
    int prev_is_separator = 1;

    if (query_cp_count < 2) {
        return 0;
    }

    while (offset < candidate.len) {
        spot_rune rune = spot_utf8_decode(candidate.data + offset, candidate.len - offset);
        int is_separator = spot_utf8_is_separator(rune.cp);

        if (!is_separator && prev_is_separator) {
            uint32_t initial = spot_utf8_fold_ascii(rune.cp);
            if (first_word) {
                if (initial != spot_utf8_fold_ascii(query_cp_at(query, 0))) {
                    return 0;
                }
                matched = 1;
                first_byte = offset;
                first_word = 0;
            } else if (matched < query_cp_count) {
                if (initial == spot_utf8_fold_ascii(query_cp_at(query, matched))) {
                    ++matched;
                    last_byte_end = offset + rune.size;
                } else {
                    ++skipped;
                }
            }
        }
        prev_is_separator = is_separator;
        offset += rune.size;
    }

    if (matched < query_cp_count || last_byte_end <= first_byte) {
        return 0;
    }

    out->kind = SPOT_MATCH_ACRONYM;
    out->start = (uint32_t)first_byte;
    out->length = (uint32_t)(last_byte_end - first_byte);
    /* 跳过的单词越多，置信度越低，但始终落在 600..640。 */
    out->quality = (uint16_t)(640u - (skipped > 10u ? 40u : (uint32_t)skipped * 4u));
    return 1;
}

/* 子序列匹配：查询字符按顺序出现即可，允许跳过中间字符。 */
static int match_fuzzy(spot_str query, spot_str candidate, spot_match* out) {
    size_t q_offset = 0;
    size_t c_offset = 0;
    size_t first_byte = (size_t)-1;
    size_t last_byte_end = 0;
    size_t query_cp_count = 0;
    size_t span_cp;

    while (q_offset < query.len) {
        spot_rune query_rune = spot_utf8_decode(query.data + q_offset, query.len - q_offset);
        int found = 0;

        while (c_offset < candidate.len) {
            spot_rune rune = spot_utf8_decode(candidate.data + c_offset, candidate.len - c_offset);
            if (spot_utf8_fold_ascii(rune.cp) == spot_utf8_fold_ascii(query_rune.cp)) {
                if (first_byte == (size_t)-1) {
                    first_byte = c_offset;
                }
                last_byte_end = c_offset + rune.size;
                c_offset += rune.size;
                found = 1;
                break;
            }
            c_offset += rune.size;
        }

        if (!found) {
            return 0;
        }
        q_offset += query_rune.size;
        ++query_cp_count;
    }

    if (first_byte == (size_t)-1 || last_byte_end <= first_byte) {
        return 0;
    }

    span_cp = spot_utf8_codepoint_count(candidate.data + first_byte, last_byte_end - first_byte);
    if (span_cp == 0 || query_cp_count * 2u < span_cp) {
        return 0;
    }

    out->kind = SPOT_MATCH_FUZZY;
    out->start = (uint32_t)first_byte;
    out->length = (uint32_t)(last_byte_end - first_byte);
    out->quality = (uint16_t)(200u + (200u * query_cp_count) / span_cp);
    return 1;
}

spot_status spot_matcher_match_counted(spot_str query, spot_str candidate, size_t query_cp, size_t candidate_cp,
                                       spot_match* out) {
    size_t offset;

    if (out == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    out->kind = SPOT_MATCH_NONE;
    out->quality = 0;
    out->start = 0;
    out->length = 0;

    if (spot_str_is_empty(query) || spot_str_is_empty(candidate)) {
        return SPOT_OK;
    }

    if (spot_str_eq_ascii_ci(query, candidate)) {
        out->kind = SPOT_MATCH_EXACT;
        out->quality = (uint16_t)SPOT_MATCH_QUALITY_MAX;
        out->length = (uint32_t)candidate.len;
        return SPOT_OK;
    }

    if (spot_str_starts_with_ascii_ci(candidate, query)) {
        size_t extra = candidate_cp > query_cp ? candidate_cp - query_cp : 0;
        uint32_t penalty = (uint32_t)(120u * extra / (candidate_cp > 0 ? candidate_cp : 1));
        /* 前缀命中的惩罚上限为 80，保证质量始终落在声明的 800..880 区间内。 */
        if (penalty > 80u) {
            penalty = 80u;
        }
        out->kind = SPOT_MATCH_PREFIX;
        out->quality = (uint16_t)(880u - penalty);
        out->length = (uint32_t)query.len;
        return SPOT_OK;
    }

    if (find_word_prefix(candidate, query, &offset)) {
        size_t offset_cp = spot_utf8_codepoint_count(candidate.data, offset);
        uint32_t penalty = (uint32_t)(50u * offset_cp / (candidate_cp > 0 ? candidate_cp : 1));
        out->kind = SPOT_MATCH_WORD_PREFIX;
        out->quality = (uint16_t)(750u - penalty);
        out->start = (uint32_t)offset;
        out->length = (uint32_t)query.len;
        return SPOT_OK;
    }

    if (match_acronym(query, candidate, query_cp, out)) {
        return SPOT_OK;
    }

    {
        const char* found = spot_str_find_ascii_ci(candidate, query);
        if (found != NULL) {
            size_t found_offset = (size_t)(found - candidate.data);
            size_t offset_cp = spot_utf8_codepoint_count(candidate.data, found_offset);
            size_t extra = candidate_cp > query_cp ? candidate_cp - query_cp : 0;
            uint32_t penalty = (uint32_t)(50u * offset_cp / (candidate_cp > 0 ? candidate_cp : 1)) +
                               (uint32_t)(20u * extra / (candidate_cp > 0 ? candidate_cp : 1));
            if (penalty > 70u) {
                penalty = 70u;
            }
            out->kind = SPOT_MATCH_SUBSTRING;
            out->quality = (uint16_t)(520u - penalty);
            out->start = (uint32_t)found_offset;
            out->length = (uint32_t)query.len;
            return SPOT_OK;
        }
    }

    if (match_fuzzy(query, candidate, out)) {
        return SPOT_OK;
    }

    return SPOT_OK;
}

spot_status spot_matcher_match(spot_str query, spot_str candidate, spot_match* out) {
    return spot_matcher_match_counted(query, candidate, spot_utf8_codepoint_count(query.data, query.len),
                                      spot_utf8_codepoint_count(candidate.data, candidate.len), out);
}

static int ascii_separator(unsigned char ch) {
    return !((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'));
}

spot_match spot_matcher_match_ascii_folded(spot_str query, spot_str candidate) {
    spot_match result = {0};
    if (query.len == 0 || query.len > candidate.len) {
        return result;
    }
    if (memcmp(query.data, candidate.data, query.len) == 0) {
        result.kind = query.len == candidate.len ? SPOT_MATCH_EXACT : SPOT_MATCH_PREFIX;
        uint32_t penalty = (uint32_t)(120u * (candidate.len - query.len) / candidate.len);
        if (penalty > 80u) {
            penalty = 80u;
        }
        result.quality = query.len == candidate.len ? 1000 : (uint16_t)(880u - penalty);
        result.length = (uint32_t)query.len;
        return result;
    }
    for (size_t i = 1; i <= candidate.len - query.len; ++i) {
        if (ascii_separator((unsigned char)candidate.data[i - 1]) &&
            memcmp(query.data, candidate.data + i, query.len) == 0) {
            result.kind = SPOT_MATCH_WORD_PREFIX;
            result.quality = (uint16_t)(750u - 50u * i / candidate.len);
            result.start = (uint32_t)i;
            result.length = (uint32_t)query.len;
            return result;
        }
    }
    if (query.len >= 2) {
        size_t matched = 0, skipped = 0, first = 0, last = 0;
        for (size_t i = 0; i < candidate.len; ++i) {
            if (ascii_separator((unsigned char)candidate.data[i]) ||
                (i != 0 && !ascii_separator((unsigned char)candidate.data[i - 1]))) {
                continue;
            }
            if (matched == 0) {
                if (candidate.data[i] != query.data[0]) {
                    break;
                }
                matched = 1;
                first = i;
            } else if (matched < query.len) {
                if (candidate.data[i] == query.data[matched]) {
                    ++matched;
                    last = i + 1;
                } else {
                    ++skipped;
                }
            }
        }
        if (matched == query.len && last > first) {
            result.kind = SPOT_MATCH_ACRONYM;
            result.quality = (uint16_t)(640u - (skipped > 10 ? 40u : skipped * 4u));
            result.start = (uint32_t)first;
            result.length = (uint32_t)(last - first);
            return result;
        }
    }
    for (size_t i = 1; i <= candidate.len - query.len; ++i) {
        if (candidate.data[i] == query.data[0] && memcmp(candidate.data + i, query.data, query.len) == 0) {
            uint32_t penalty = (uint32_t)(50u * i / candidate.len + 20u * (candidate.len - query.len) / candidate.len);
            if (penalty > 70u) {
                penalty = 70u;
            }
            result.kind = SPOT_MATCH_SUBSTRING;
            result.quality = (uint16_t)(520u - penalty);
            result.start = (uint32_t)i;
            result.length = (uint32_t)query.len;
            return result;
        }
    }
    size_t offset = 0, first = 0;
    for (size_t q = 0; q < query.len; ++q) {
        const char* found = (const char*)memchr(candidate.data + offset, query.data[q], candidate.len - offset);
        if (found == NULL) {
            return result;
        }
        if (q == 0) {
            first = (size_t)(found - candidate.data);
        }
        offset = (size_t)(found - candidate.data) + 1;
    }
    const size_t span = offset - first;
    if (query.len * 2u >= span) {
        result.kind = SPOT_MATCH_FUZZY;
        result.quality = (uint16_t)(200u + 200u * query.len / span);
        result.start = (uint32_t)first;
        result.length = (uint32_t)span;
    }
    return result;
}

const char* spot_match_kind_name(spot_match_kind kind) {
    switch (kind) {
    case SPOT_MATCH_NONE:
        return "none";
    case SPOT_MATCH_EXACT:
        return "exact";
    case SPOT_MATCH_PREFIX:
        return "prefix";
    case SPOT_MATCH_WORD_PREFIX:
        return "word_prefix";
    case SPOT_MATCH_ACRONYM:
        return "acronym";
    case SPOT_MATCH_SUBSTRING:
        return "substring";
    case SPOT_MATCH_FUZZY:
        return "fuzzy";
    default:
        return "unknown";
    }
}
