#include "spot/search/matcher.h"
#include "matcher_internal.h"

#include "spot/common/pinyin.h"
#include "spot/common/utf8.h"
#include <stdlib.h>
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

static uint32_t fold_cp(uint32_t cp) {
    return spot_utf8_fold_case(cp);
}

static int folded_equal(spot_str a, spot_str b) {
    size_t ia = 0;
    size_t ib = 0;

    while (ia < a.len && ib < b.len) {
        spot_rune ra = spot_utf8_decode(a.data + ia, a.len - ia);
        spot_rune rb = spot_utf8_decode(b.data + ib, b.len - ib);
        if (fold_cp(ra.cp) != fold_cp(rb.cp)) {
            return 0;
        }
        ia += ra.size;
        ib += rb.size;
    }
    return ia == a.len && ib == b.len;
}

/* 从候选的码点边界 offset 起比较折叠后的 query；返回匹配消耗的候选字节数，0 表示不匹配。 */
static size_t folded_prefix_len(spot_str candidate, size_t offset, spot_str query) {
    size_t c = offset;
    size_t q = 0;

    if (query.len == 0) {
        return 0;
    }
    while (q < query.len) {
        spot_rune rc;
        spot_rune rq;
        if (c >= candidate.len) {
            return 0;
        }
        rc = spot_utf8_decode(candidate.data + c, candidate.len - c);
        rq = spot_utf8_decode(query.data + q, query.len - q);
        if (fold_cp(rc.cp) != fold_cp(rq.cp)) {
            return 0;
        }
        c += rc.size;
        q += rq.size;
    }
    return c - offset;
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

/* 取候选串中首个「单词前缀」命中的字节偏移与长度；未命中返回 0。 */
static int find_word_prefix(spot_str candidate, spot_str query, size_t* out_offset, size_t* out_length) {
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
        const size_t matched = folded_prefix_len(candidate, offset, query);
        if (matched != 0) {
            *out_offset = offset;
            *out_length = matched;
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
            uint32_t initial = fold_cp(rune.cp);
            if (first_word) {
                if (initial != fold_cp(query_cp_at(query, 0))) {
                    return 0;
                }
                matched = 1;
                first_byte = offset;
                first_word = 0;
            } else if (matched < query_cp_count) {
                if (initial == fold_cp(query_cp_at(query, matched))) {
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
            if (fold_cp(rune.cp) == fold_cp(query_rune.cp)) {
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

typedef struct pinyin_map_entry {
    uint32_t variant_start;
    uint32_t variant_length;
    uint32_t source_start;
    uint32_t source_end;
} pinyin_map_entry;

typedef struct pinyin_builder {
    char* data;
    size_t len;
    size_t capacity;
    pinyin_map_entry* entries;
    size_t entry_count;
    size_t entry_capacity;
    int failed;
} pinyin_builder;

static void builder_bytes(pinyin_builder* builder, const void* data, size_t size) {
    if (builder->failed || size == 0) {
        return;
    }
    if (size > builder->capacity - builder->len) {
        builder->failed = 1;
        return;
    }
    memcpy(builder->data + builder->len, data, size);
    builder->len += size;
}

static void builder_char(pinyin_builder* builder, char ch) {
    builder_bytes(builder, &ch, 1);
}

static void builder_entry(pinyin_builder* builder, uint32_t variant_start, uint32_t variant_length,
                          uint32_t source_start, uint32_t source_end) {
    if (builder->failed || builder->entry_count >= builder->entry_capacity) {
        builder->failed = 1;
        return;
    }
    builder->entries[builder->entry_count++] =
        (pinyin_map_entry){variant_start, variant_length, source_start, source_end};
}

static int has_non_ascii(spot_str text) {
    size_t i;

    for (i = 0; i < text.len; ++i) {
        if ((unsigned char)text.data[i] >= 0x80u) {
            return 1;
        }
    }
    return 0;
}

static int query_is_ascii_letters(spot_str query) {
    size_t i;
    int letters = 0;

    for (i = 0; i < query.len; ++i) {
        const unsigned char ch = (unsigned char)query.data[i];
        if (ch >= 0x80u) {
            return 0;
        }
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) {
            letters = 1;
        }
    }
    return letters;
}

/*
 * 统计候选中的多音字位置（最多跟踪前 3 个，用读数位图枚举主/次读音组合）。
 */
static int scan_pinyin_candidate(spot_str candidate, size_t* out_poly_count) {
    size_t offset = 0;
    size_t poly_count = 0;
    int has_pinyin = 0;

    while (offset < candidate.len) {
        const spot_rune rune = spot_utf8_decode(candidate.data + offset, candidate.len - offset);
        const char* readings[2] = {NULL, NULL};
        const size_t reading_count = spot_pinyin_readings(rune.cp, readings);
        offset += rune.size;
        if (reading_count != 0) {
            has_pinyin = 1;
            if (reading_count > 1 && poly_count < 3) {
                ++poly_count;
            }
        }
    }
    *out_poly_count = poly_count;
    return has_pinyin;
}

/*
 * 构造拼音视图：
 *   - spaced = 0：汉字按所选读音展开并直接拼接（"微信" -> "weixin"），其余字节原样保留；
 *   - spaced = 1：音节与相邻汉字/ASCII 词之间插入空格（"微信" -> "wei xin"），供首字母缩写规则使用；
 *   - reading_mask 的位选择前 3 个多音字使用主读音(0)还是次读音(1)。
 * 每个源码点记录一段映射，匹配结果可映射回候选 UTF-8 字节区间。
 */
static void build_pinyin_view(spot_str candidate, int spaced, uint32_t reading_mask, pinyin_builder* builder,
                              int* has_pinyin) {
    size_t offset = 0;
    size_t poly_index = 0;
    int prev_kind = 0; /* 0 起始, 1 汉字读音, 2 ASCII 字母数字, 3 其它/分隔符 */

    builder->len = 0;
    builder->entry_count = 0;
    builder->failed = 0;
    while (offset < candidate.len) {
        const spot_rune rune = spot_utf8_decode(candidate.data + offset, candidate.len - offset);
        const size_t source_start = offset;
        const size_t source_end = offset + rune.size;
        const size_t variant_start = builder->len;
        const char* readings[2] = {NULL, NULL};
        const size_t reading_count = spot_pinyin_readings(rune.cp, readings);
        int kind;

        if (reading_count != 0) {
            const char* chosen = readings[0];
            if (reading_count > 1) {
                if (poly_index < 3 && (reading_mask & (1u << poly_index)) != 0) {
                    chosen = readings[1];
                }
                ++poly_index;
            }
            kind = 1;
            if (spaced && prev_kind != 0 && prev_kind != 3) {
                builder_char(builder, ' ');
            }
            builder_bytes(builder, chosen, strlen(chosen));
            *has_pinyin = 1;
        } else if (rune.cp < 0x80u && spot_utf8_is_ascii_alnum(rune.cp)) {
            kind = 2;
            if (spaced && prev_kind == 1) {
                builder_char(builder, ' ');
            }
            builder_bytes(builder, candidate.data + source_start, rune.size);
        } else {
            kind = 3;
            builder_bytes(builder, candidate.data + source_start, rune.size);
        }
        builder_entry(builder, (uint32_t)variant_start, (uint32_t)(builder->len - variant_start),
                      (uint32_t)source_start, (uint32_t)source_end);
        prev_kind = kind;
        offset = source_end;
    }
}

static int map_variant_span(const pinyin_builder* builder, size_t start, size_t length, uint32_t* out_start,
                            uint32_t* out_length) {
    size_t first = (size_t)-1;
    size_t last = (size_t)-1;
    size_t i;
    const size_t end = start + length;

    if (length == 0) {
        return 0;
    }
    for (i = 0; i < builder->entry_count; ++i) {
        const pinyin_map_entry* entry = &builder->entries[i];
        if (entry->variant_length == 0) {
            continue;
        }
        if (entry->variant_start + entry->variant_length <= start) {
            continue;
        }
        if (entry->variant_start >= end) {
            break;
        }
        if (first == (size_t)-1) {
            first = i;
        }
        last = i;
    }
    if (first == (size_t)-1) {
        return 0;
    }
    *out_start = builder->entries[first].source_start;
    *out_length = builder->entries[last].source_end - *out_start;
    return 1;
}

static uint16_t pinyin_quality(spot_match_kind kind) {
    switch (kind) {
    case SPOT_MATCH_EXACT:
    case SPOT_MATCH_PREFIX:
        return 440u;
    case SPOT_MATCH_WORD_PREFIX:
        return 436u;
    case SPOT_MATCH_ACRONYM:
        return 432u;
    case SPOT_MATCH_SUBSTRING:
        return 428u;
    case SPOT_MATCH_FUZZY:
        return 424u;
    default:
        return 420u;
    }
}

static int match_pinyin(spot_str query, spot_str candidate, size_t query_cp, spot_match* out) {
    char stack_data[832];
    pinyin_map_entry stack_entries[260];
    char* heap_data = NULL;
    pinyin_map_entry* heap_entries = NULL;
    pinyin_builder builder;
    int has_pinyin = 0;
    uint16_t best_quality = 0;
    uint32_t best_start = 0;
    uint32_t best_length = 0;
    int spaced;
    size_t poly_count = 0;
    uint32_t mask_count;

    if (!query_is_ascii_letters(query) || !has_non_ascii(candidate) || !scan_pinyin_candidate(candidate, &poly_count)) {
        return 0;
    }
    mask_count = 1u << poly_count;
    if (candidate.len <= 256) {
        builder.data = stack_data;
        builder.capacity = sizeof(stack_data);
        builder.entries = stack_entries;
        builder.entry_capacity = sizeof(stack_entries) / sizeof(stack_entries[0]);
    } else {
        const size_t capacity = candidate.len * 3u + 64u;
        heap_data = (char*)malloc(capacity);
        heap_entries = (pinyin_map_entry*)malloc((candidate.len + 2u) * sizeof(pinyin_map_entry));
        if (heap_data == NULL || heap_entries == NULL) {
            free(heap_data);
            free(heap_entries);
            return 0;
        }
        builder.data = heap_data;
        builder.capacity = capacity;
        builder.entries = heap_entries;
        builder.entry_capacity = candidate.len + 2u;
    }

    for (spaced = 0; spaced <= 1; ++spaced) {
        uint32_t reading_mask;
        for (reading_mask = 0; reading_mask < mask_count; ++reading_mask) {
            spot_match variant_match = {0};
            uint32_t source_start = 0;
            uint32_t source_length = 0;
            uint16_t quality;

            has_pinyin = 0;
            build_pinyin_view(candidate, spaced, reading_mask, &builder, &has_pinyin);
            if (builder.failed || !has_pinyin) {
                continue;
            }
            spot_matcher_match_counted(query, spot_str_from(builder.data, builder.len), query_cp,
                                       spot_utf8_codepoint_count(builder.data, builder.len), &variant_match);
            if (variant_match.kind == SPOT_MATCH_NONE) {
                continue;
            }
            if (!map_variant_span(&builder, variant_match.start, variant_match.length, &source_start, &source_length)) {
                continue;
            }
            quality = pinyin_quality(variant_match.kind);
            if (quality > best_quality) {
                best_quality = quality;
                best_start = source_start;
                best_length = source_length;
            }
        }
    }
    free(heap_data);
    free(heap_entries);
    if (best_quality == 0) {
        return 0;
    }
    out->kind = SPOT_MATCH_PINYIN;
    out->quality = best_quality;
    out->start = best_start;
    out->length = best_length;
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

    if (folded_equal(query, candidate)) {
        out->kind = SPOT_MATCH_EXACT;
        out->quality = (uint16_t)SPOT_MATCH_QUALITY_MAX;
        out->length = (uint32_t)candidate.len;
        return SPOT_OK;
    }

    {
        const size_t matched = folded_prefix_len(candidate, 0, query);
        if (matched != 0) {
            size_t extra = candidate_cp > query_cp ? candidate_cp - query_cp : 0;
            uint32_t penalty = (uint32_t)(120u * extra / (candidate_cp > 0 ? candidate_cp : 1));
            /* 前缀命中的惩罚上限为 80，保证质量始终落在声明的 800..880 区间内。 */
            if (penalty > 80u) {
                penalty = 80u;
            }
            out->kind = SPOT_MATCH_PREFIX;
            out->quality = (uint16_t)(880u - penalty);
            out->length = (uint32_t)matched;
            return SPOT_OK;
        }
    }

    {
        size_t matched = 0;
        if (find_word_prefix(candidate, query, &offset, &matched)) {
            size_t offset_cp = spot_utf8_codepoint_count(candidate.data, offset);
            uint32_t penalty = (uint32_t)(50u * offset_cp / (candidate_cp > 0 ? candidate_cp : 1));
            out->kind = SPOT_MATCH_WORD_PREFIX;
            out->quality = (uint16_t)(750u - penalty);
            out->start = (uint32_t)offset;
            out->length = (uint32_t)matched;
            return SPOT_OK;
        }
    }

    if (match_acronym(query, candidate, query_cp, out)) {
        return SPOT_OK;
    }

    {
        size_t scan = 0;
        while (scan < candidate.len) {
            const size_t matched = folded_prefix_len(candidate, scan, query);
            if (matched != 0) {
                size_t offset_cp = spot_utf8_codepoint_count(candidate.data, scan);
                size_t extra = candidate_cp > query_cp ? candidate_cp - query_cp : 0;
                uint32_t penalty = (uint32_t)(50u * offset_cp / (candidate_cp > 0 ? candidate_cp : 1)) +
                                   (uint32_t)(20u * extra / (candidate_cp > 0 ? candidate_cp : 1));
                if (penalty > 70u) {
                    penalty = 70u;
                }
                out->kind = SPOT_MATCH_SUBSTRING;
                out->quality = (uint16_t)(520u - penalty);
                out->start = (uint32_t)scan;
                out->length = (uint32_t)matched;
                return SPOT_OK;
            }
            const spot_rune rune = spot_utf8_decode(candidate.data + scan, candidate.len - scan);
            scan += rune.size;
        }
    }

    if (match_pinyin(query, candidate, query_cp, out)) {
        return SPOT_OK;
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
    case SPOT_MATCH_PINYIN:
        return "pinyin";
    case SPOT_MATCH_FUZZY:
        return "fuzzy";
    default:
        return "unknown";
    }
}
