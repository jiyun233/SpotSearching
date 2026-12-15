#include "spot/index/file_index.h"

#include <stdlib.h>
#include <string.h>

#include "spot/common/pinyin.h"
#include "spot/common/utf8.h"
#include "spot/search/scorer.h"
#include "../search/matcher_internal.h"
#include "sqlite3.h"

typedef struct file_row {
    uint64_t id;
    uint64_t mask;
    uint32_t name_offset;
    uint32_t fold_offset;
    uint32_t name_length;
    uint32_t fold_length;
    uint32_t parent;
    uint32_t codepoints;
    spot_item_kind kind;
} file_row;

typedef struct posting {
    uint32_t cp;
    uint32_t* rows;
    size_t count;
    size_t capacity;
    int occupied;
} posting;

struct spot_file_index {
    file_row* rows;
    size_t count;
    size_t capacity;
    char* strings;
    size_t string_count;
    size_t string_capacity;
    posting* postings;
    size_t posting_count;
    size_t posting_capacity;
    uint32_t* sorted;
    size_t sorted_count;
    /* Euler tour of the directory forest (built once, immutable afterwards):
     * descendants of row r are euler[tin[r]..tout[r]). */
    uint32_t* tin;
    uint32_t* tout;
    uint32_t* euler;
    int built;
};

static int cancelled(const spot_cancel_source* cancel) {
    return cancel != NULL && spot_cancel_source_is_cancelled(cancel);
}

static uint64_t character_mask(uint32_t cp) {
    return UINT64_C(1) << ((cp * 2654435761u) >> 26u);
}

static spot_str row_name(const spot_file_index* index, uint32_t ordinal, int folded) {
    const file_row* row = &index->rows[ordinal];
    return spot_str_from(index->strings + (folded ? row->fold_offset : row->name_offset),
                         folded ? row->fold_length : row->name_length);
}

spot_file_index* spot_file_index_create(void) {
    return (spot_file_index*)calloc(1, sizeof(spot_file_index));
}

static void clear_postings(spot_file_index* index) {
    for (size_t i = 0; i < index->posting_capacity; ++i) {
        free(index->postings[i].rows);
    }
    free(index->postings);
    free(index->sorted);
    index->postings = NULL;
    index->sorted = NULL;
    index->posting_capacity = index->posting_count = index->sorted_count = 0;
}

static void clear_tree(spot_file_index* index) {
    free(index->tin);
    free(index->tout);
    free(index->euler);
    index->tin = NULL;
    index->tout = NULL;
    index->euler = NULL;
}

void spot_file_index_destroy(spot_file_index* index) {
    if (index != NULL) {
        clear_postings(index);
        clear_tree(index);
        free(index->rows);
        free(index->strings);
        free(index);
    }
}

spot_status spot_file_index_add(spot_file_index* index, const spot_file_entry* entry) {
    if (index == NULL || entry == NULL || index->built || entry->id == 0 || spot_str_is_empty(entry->name) ||
        index->count >= UINT32_MAX || entry->name.len > UINT32_MAX || entry->search_name.len > UINT32_MAX ||
        (entry->parent != SPOT_FILE_NO_PARENT && entry->parent >= index->count) ||
        (entry->kind != SPOT_ITEM_FILE && entry->kind != SPOT_ITEM_FOLDER)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if ((entry->parent == SPOT_FILE_NO_PARENT && entry->kind != SPOT_ITEM_FOLDER) ||
        (entry->parent != SPOT_FILE_NO_PARENT &&
         (index->rows[entry->parent].kind != SPOT_ITEM_FOLDER || (entry->name.len == 1 && entry->name.data[0] == '.') ||
          (entry->name.len == 2 && memcmp(entry->name.data, "..", 2) == 0) ||
          memchr(entry->name.data, '/', entry->name.len) != NULL ||
          memchr(entry->name.data, '\\', entry->name.len) != NULL)) ||
        memchr(entry->name.data, '\0', entry->name.len) != NULL ||
        (entry->search_name.len != 0 && entry->search_name.data == NULL)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    const spot_str folded = spot_str_is_empty(entry->search_name) ? entry->name : entry->search_name;
    int share_name = entry->name.len == folded.len && memcmp(entry->name.data, folded.data, folded.len) == 0;
    if (share_name) {
        for (size_t i = 0; i < folded.len; ++i) {
            if (folded.data[i] >= 'A' && folded.data[i] <= 'Z') {
                share_name = 0;
                break;
            }
        }
    }
    if (entry->name.len > SIZE_MAX - index->string_count ||
        folded.len > SIZE_MAX - index->string_count - entry->name.len) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    const size_t needed = index->string_count + entry->name.len + (share_name ? 0 : folded.len);
    if (needed > UINT32_MAX) {
        return SPOT_ERR_BUFFER_TOO_SMALL;
    }
    if (needed > index->string_capacity) {
        size_t next = index->string_capacity == 0 ? 4096 : index->string_capacity;
        while (next < needed && next <= SIZE_MAX / 2) {
            next *= 2;
        }
        if (next < needed) {
            next = needed;
        }
        char* grown = (char*)realloc(index->strings, next);
        if (grown == NULL) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        index->strings = grown;
        index->string_capacity = next;
    }
    if (index->count == index->capacity) {
        const size_t next = index->capacity == 0 ? 1024 : index->capacity * 2;
        if (next > SIZE_MAX / sizeof(file_row)) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        file_row* grown = (file_row*)realloc(index->rows, next * sizeof(file_row));
        if (grown == NULL) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        index->rows = grown;
        index->capacity = next;
    }
    file_row row = {.id = entry->id,
                    .name_offset = (uint32_t)index->string_count,
                    .fold_offset = (uint32_t)(index->string_count + (share_name ? 0 : entry->name.len)),
                    .name_length = (uint32_t)entry->name.len,
                    .fold_length = (uint32_t)folded.len,
                    .parent = entry->parent,
                    .codepoints = (uint32_t)spot_utf8_codepoint_count(folded.data, folded.len),
                    .kind = entry->kind};
    memcpy(index->strings + row.name_offset, entry->name.data, entry->name.len);
    if (!share_name) {
        memcpy(index->strings + row.fold_offset, folded.data, folded.len);
    }
    for (size_t i = 0; i < folded.len; ++i) {
        char* ch = &index->strings[row.fold_offset + i];
        if (*ch >= 'A' && *ch <= 'Z') {
            *ch = (char)(*ch + ('a' - 'A'));
        }
    }
    index->string_count = needed;
    index->rows[index->count++] = row;
    return SPOT_OK;
}

static posting* find_posting(const spot_file_index* index, uint32_t cp) {
    if (index->posting_capacity == 0) {
        return NULL;
    }
    size_t slot = (size_t)(cp * 2654435761u) & (index->posting_capacity - 1);
    while (index->postings[slot].occupied && index->postings[slot].cp != cp) {
        slot = (slot + 1) & (index->posting_capacity - 1);
    }
    return &index->postings[slot];
}

static spot_status add_posting(spot_file_index* index, uint32_t cp, uint32_t ordinal) {
    if ((index->posting_count + 1) * 2 >= index->posting_capacity) {
        const size_t next = index->posting_capacity == 0 ? 128 : index->posting_capacity * 2;
        posting* grown = (posting*)calloc(next, sizeof(posting));
        if (grown == NULL) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        posting* old = index->postings;
        const size_t old_capacity = index->posting_capacity;
        index->postings = grown;
        index->posting_capacity = next;
        for (size_t i = 0; i < old_capacity; ++i) {
            if (old[i].occupied) {
                *find_posting(index, old[i].cp) = old[i];
            }
        }
        free(old);
    }
    posting* list = find_posting(index, cp);
    if (!list->occupied) {
        list->occupied = 1;
        list->cp = cp;
        ++index->posting_count;
    }
    /* Rows are visited in ordinal order, so this also removes repeated runes. */
    if (list->count != 0 && list->rows[list->count - 1] == ordinal) {
        return SPOT_OK;
    }
    if (list->count == list->capacity) {
        const size_t next = list->capacity == 0 ? 16 : list->capacity * 2;
        uint32_t* grown = (uint32_t*)realloc(list->rows, next * sizeof(uint32_t));
        if (grown == NULL) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        list->rows = grown;
        list->capacity = next;
    }
    list->rows[list->count++] = ordinal;
    return SPOT_OK;
}

static int compare_names(const spot_file_index* index, uint32_t left, uint32_t right) {
    const spot_str a = row_name(index, left, 1);
    const spot_str b = row_name(index, right, 1);
    const int cmp = memcmp(a.data, b.data, a.len < b.len ? a.len : b.len);
    if (cmp != 0) {
        return cmp;
    }
    if (a.len != b.len) {
        return a.len < b.len ? -1 : 1;
    }
    return left < right ? -1 : left != right;
}

typedef struct tree_frame {
    uint32_t row;
    uint32_t next_child;
} tree_frame;

static spot_status build_tree(spot_file_index* index, const spot_cancel_source* cancel) {
    const size_t count = index->count;
    index->tin = (uint32_t*)malloc((count == 0 ? 1 : count) * sizeof(uint32_t));
    index->tout = (uint32_t*)malloc((count == 0 ? 1 : count) * sizeof(uint32_t));
    index->euler = (uint32_t*)malloc((count == 0 ? 1 : count) * sizeof(uint32_t));
    uint32_t* head = (uint32_t*)malloc((count == 0 ? 1 : count) * sizeof(uint32_t));
    uint32_t* next = (uint32_t*)malloc((count == 0 ? 1 : count) * sizeof(uint32_t));
    tree_frame* stack = (tree_frame*)malloc((count == 0 ? 1 : count) * sizeof(tree_frame));
    spot_status status = SPOT_OK;
    if (index->tin == NULL || index->tout == NULL || index->euler == NULL || head == NULL || next == NULL ||
        stack == NULL) {
        status = SPOT_ERR_OUT_OF_MEMORY;
        goto done;
    }
    for (size_t i = 0; i < count; ++i) {
        head[i] = UINT32_MAX;
        next[i] = UINT32_MAX;
    }
    for (size_t i = 0; i < count; ++i) {
        const uint32_t parent = index->rows[i].parent;
        if (parent != SPOT_FILE_NO_PARENT) {
            next[i] = head[parent];
            head[parent] = (uint32_t)i;
        }
    }
    uint32_t order = 0;
    for (size_t root = 0; root < count; ++root) {
        if (index->rows[root].parent != SPOT_FILE_NO_PARENT) {
            continue;
        }
        if (cancelled(cancel)) {
            status = SPOT_ERR_CANCELLED;
            goto done;
        }
        size_t top = 0;
        index->tin[root] = order;
        index->euler[order++] = (uint32_t)root;
        stack[top++] = (tree_frame){(uint32_t)root, head[root]};
        while (top != 0) {
            tree_frame* frame = &stack[top - 1];
            if (frame->next_child == UINT32_MAX) {
                index->tout[frame->row] = order;
                --top;
                continue;
            }
            if (cancelled(cancel)) {
                status = SPOT_ERR_CANCELLED;
                goto done;
            }
            const uint32_t child = frame->next_child;
            frame->next_child = next[child];
            index->tin[child] = order;
            index->euler[order++] = child;
            stack[top++] = (tree_frame){child, head[child]};
        }
    }
    if (order != count) {
        /* parent ordinals always point backwards, so every row must hang off a root. */
        status = SPOT_ERR_PARSE;
    }
done:
    free(head);
    free(next);
    free(stack);
    if (status != SPOT_OK) {
        clear_tree(index);
    }
    return status;
}

spot_status spot_file_index_build(spot_file_index* index, const spot_cancel_source* cancel) {
    if (index == NULL || index->built) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    clear_postings(index);
    clear_tree(index);
    index->sorted = (uint32_t*)malloc((index->count == 0 ? 1 : index->count) * sizeof(uint32_t));
    if (index->sorted == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    {
        const spot_status tree_status = build_tree(index, cancel);
        if (tree_status != SPOT_OK) {
            clear_postings(index);
            return tree_status;
        }
    }
    for (size_t i = 0; i < index->count; ++i) {
        if (cancelled(cancel)) {
            clear_postings(index);
            return SPOT_ERR_CANCELLED;
        }
        if (index->rows[i].parent == SPOT_FILE_NO_PARENT) {
            continue;
        }
        index->sorted[index->sorted_count++] = (uint32_t)i;
        const spot_str text = row_name(index, (uint32_t)i, 1);
        for (size_t offset = 0; offset < text.len;) {
            const spot_rune rune = spot_utf8_decode(text.data + offset, text.len - offset);
            const uint32_t cp = spot_utf8_fold_case(rune.cp);
            const char* readings[2] = {NULL, NULL};
            const size_t reading_count = spot_pinyin_readings(rune.cp, readings);
            spot_status status;
            index->rows[i].mask |= character_mask(cp);
            status = add_posting(index, cp, (uint32_t)i);
            if (status != SPOT_OK) {
                clear_postings(index);
                return status;
            }
            for (size_t r = 0; r < reading_count; ++r) {
                const char* syllable = readings[r];
                for (const char* letter = syllable; *letter != '\0'; ++letter) {
                    const uint32_t key = (uint32_t)(unsigned char)*letter;
                    index->rows[i].mask |= character_mask(key);
                    status = add_posting(index, key, (uint32_t)i);
                    if (status != SPOT_OK) {
                        clear_postings(index);
                        return status;
                    }
                }
            }
            offset += rune.size;
        }
    }
    uint32_t* scratch = (uint32_t*)malloc((index->sorted_count == 0 ? 1 : index->sorted_count) * sizeof(uint32_t));
    if (scratch == NULL) {
        clear_postings(index);
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    for (size_t width = 1; width < index->sorted_count; width *= 2) {
        for (size_t start = 0; start < index->sorted_count; start += width * 2) {
            if (cancelled(cancel)) {
                free(scratch);
                clear_postings(index);
                return SPOT_ERR_CANCELLED;
            }
            const size_t middle = start + width < index->sorted_count ? start + width : index->sorted_count;
            const size_t end = start + width * 2 < index->sorted_count ? start + width * 2 : index->sorted_count;
            size_t a = start, b = middle, dest = start;
            while (a < middle || b < end) {
                if (b == end || (a < middle && compare_names(index, index->sorted[a], index->sorted[b]) <= 0)) {
                    scratch[dest++] = index->sorted[a++];
                } else {
                    scratch[dest++] = index->sorted[b++];
                }
            }
        }
        memcpy(index->sorted, scratch, index->sorted_count * sizeof(uint32_t));
    }
    free(scratch);
    /* Published snapshots never grow: release build-time geometric spare space. */
    for (size_t i = 0; i < index->posting_capacity; ++i) {
        posting* list = &index->postings[i];
        if (list->count != 0 && list->count < list->capacity) {
            uint32_t* compact = (uint32_t*)realloc(list->rows, list->count * sizeof(uint32_t));
            if (compact != NULL) {
                list->rows = compact;
                list->capacity = list->count;
            }
        }
    }
    if (index->count != 0 && index->count < index->capacity) {
        file_row* compact = (file_row*)realloc(index->rows, index->count * sizeof(file_row));
        if (compact != NULL) {
            index->rows = compact;
            index->capacity = index->count;
        }
    }
    if (index->string_count != 0 && index->string_count < index->string_capacity) {
        char* compact = (char*)realloc(index->strings, index->string_count);
        if (compact != NULL) {
            index->strings = compact;
            index->string_capacity = index->string_count;
        }
    }
    index->built = 1;
    return SPOT_OK;
}

size_t spot_file_index_count(const spot_file_index* index) {
    return index == NULL ? 0 : index->count;
}

size_t spot_file_index_memory_bytes(const spot_file_index* index) {
    if (index == NULL) {
        return 0;
    }
    size_t bytes = sizeof(*index) + index->capacity * sizeof(file_row) + index->string_capacity +
                   index->posting_capacity * sizeof(posting) + index->count * sizeof(uint32_t) +
                   index->count * 3 * sizeof(uint32_t);
    for (size_t i = 0; i < index->posting_capacity; ++i) {
        bytes += index->postings[i].capacity * sizeof(uint32_t);
    }
    return bytes;
}

spot_status spot_file_index_get(const spot_file_index* index, uint32_t ordinal, spot_file_entry* out) {
    if (index == NULL || ordinal >= index->count || out == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    const file_row* row = &index->rows[ordinal];
    *out = (spot_file_entry){.id = row->id,
                             .parent = row->parent,
                             .kind = row->kind,
                             .name = row_name(index, ordinal, 0),
                             .search_name = row_name(index, ordinal, 1)};
    return SPOT_OK;
}

static int better(const spot_file_index* index, spot_file_match left, spot_file_match right) {
    if (left.score != right.score) {
        return left.score > right.score;
    }
    const uint64_t a = index->rows[left.ordinal].id, b = index->rows[right.ordinal].id;
    return a != b ? a < b : left.ordinal < right.ordinal;
}

static void sift_down(const spot_file_index* index, spot_file_match* heap, size_t count, size_t slot) {
    for (;;) {
        size_t worst = slot;
        const size_t left = slot * 2 + 1, right = left + 1;
        if (left < count && better(index, heap[worst], heap[left])) {
            worst = left;
        }
        if (right < count && better(index, heap[worst], heap[right])) {
            worst = right;
        }
        if (worst == slot) {
            return;
        }
        const spot_file_match temp = heap[slot];
        heap[slot] = heap[worst];
        heap[worst] = temp;
        slot = worst;
    }
}

static void offer(const spot_file_index* index, spot_file_match* heap, size_t* count, size_t limit,
                  spot_file_match value) {
    if (*count == limit) {
        if (better(index, value, heap[0])) {
            heap[0] = value;
            sift_down(index, heap, *count, 0);
        }
        return;
    }
    size_t slot = (*count)++;
    heap[slot] = value;
    while (slot != 0) {
        const size_t parent = (slot - 1) / 2;
        if (!better(index, heap[parent], heap[slot])) {
            break;
        }
        const spot_file_match temp = heap[parent];
        heap[parent] = heap[slot];
        heap[slot] = temp;
        slot = parent;
    }
}

static int space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

static spot_match match_text(spot_str term, size_t term_cp, spot_str text, uint32_t text_cp) {
    spot_match match = {0};
    if (term_cp == term.len && text_cp == text.len) {
        return spot_matcher_match_ascii_folded(term, text);
    }
    spot_matcher_match_counted(term, text, term_cp, text_cp, &match);
    return match;
}

/* Every match mode requires the term's bytes to be an ordered subsequence.
 * This cheap necessary test also checks repeated characters. UTF-8 byte
 * matches may admit false positives, which the actual matcher rejects. */
static int subsequence_folded(spot_str term, spot_str text) {
    size_t position = 0;
    size_t i;
    for (i = 0; i < term.len; ++i) {
        if ((unsigned char)term.data[i] >= 0x80u) {
            return 1; /* Unicode 折叠/拼音候选交给完整匹配器判断 */
        }
    }
    for (i = 0; i < text.len; ++i) {
        if ((unsigned char)text.data[i] >= 0x80u) {
            return 1;
        }
    }
    for (size_t q = 0; q < term.len; ++q) {
        unsigned char ch = (unsigned char)term.data[q];
        if (ch >= 'A' && ch <= 'Z') {
            ch = (unsigned char)(ch + ('a' - 'A'));
        }
        const char* found = (const char*)memchr(text.data + position, ch, text.len - position);
        if (found == NULL) {
            return 0;
        }
        position = (size_t)(found - text.data) + 1;
    }
    return 1;
}

/* Path-component matches rank below direct filename matches. */
static uint16_t path_quality(uint16_t quality) {
    uint32_t scaled = ((uint32_t)quality * 3u) / 4u;
    if (scaled > 750u) {
        scaled = 750u;
    }
    return (uint16_t)scaled;
}

/* Query terms match the basename, or any ancestor directory component (root rows excluded). */
static spot_file_match match_components(const spot_file_index* index, uint32_t ordinal, spot_str query, size_t query_cp,
                                        int single_term) {
    spot_file_match result = {.ordinal = ordinal};
    const spot_str own = row_name(index, ordinal, 1);
    uint32_t total = 0, terms = 0;
    for (size_t offset = 0; offset < query.len;) {
        while (offset < query.len && space(query.data[offset])) {
            ++offset;
        }
        const size_t start = offset;
        while (offset < query.len && !space(query.data[offset])) {
            ++offset;
        }
        if (start == offset) {
            continue;
        }
        const spot_str term = spot_str_from(query.data + start, offset - start);
        const size_t term_cp = single_term ? query_cp : spot_utf8_codepoint_count(term.data, term.len);
        spot_match best = {0};
        if (subsequence_folded(term, own)) {
            best = match_text(term, term_cp, own, index->rows[ordinal].codepoints);
        }
        for (uint32_t parent = index->rows[ordinal].parent; parent != SPOT_FILE_NO_PARENT;
             parent = index->rows[parent].parent) {
            if (index->rows[parent].parent == SPOT_FILE_NO_PARENT) {
                break;
            }
            const spot_str name = row_name(index, parent, 1);
            if (!subsequence_folded(term, name)) {
                continue;
            }
            const spot_match match = match_text(term, term_cp, name, index->rows[parent].codepoints);
            if (match.kind == SPOT_MATCH_NONE) {
                continue;
            }
            const uint16_t quality = path_quality(match.quality);
            if (quality > best.quality) {
                best.quality = quality;
                best.kind = match.kind;
            }
        }
        if (best.kind == SPOT_MATCH_NONE) {
            result.quality = 0;
            return result;
        }
        total += best.quality;
        ++terms;
        if (best.kind > result.match) {
            result.match = best.kind;
        }
    }
    result.quality = (uint16_t)(terms == 0 ? 0 : total / terms);
    const spot_score_input score = {.match_quality = result.quality, .source = SPOT_SOURCE_INDEX};
    result.score = spot_scorer_score(&score, 0);
    return result;
}

static int prefix_compare(spot_str text, spot_str query) {
    const size_t length = text.len < query.len ? text.len : query.len;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char a = (unsigned char)text.data[i];
        unsigned char b = (unsigned char)query.data[i];
        if (b >= 'A' && b <= 'Z') {
            b = (unsigned char)(b + ('a' - 'A'));
        }
        if (a != b) {
            return a < b ? -1 : 1;
        }
    }
    return text.len < query.len ? -1 : 0;
}

static int mark_candidate(uint8_t* marks, uint32_t ordinal) {
    uint8_t bit = (uint8_t)(1u << (ordinal & 7u));
    uint8_t* byte = &marks[ordinal >> 3u];
    if ((*byte & bit) != 0) {
        return 0;
    }
    *byte |= bit;
    return 1;
}

static spot_status search_folded(const spot_file_index* index, spot_str query, size_t limit,
                                 const spot_cancel_source* cancel, spot_file_match* matches, size_t* count) {
    if (index == NULL || !index->built || count == NULL || (limit != 0 && matches == NULL) ||
        (query.len != 0 && query.data == NULL)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    *count = 0;
    if (cancelled(cancel)) {
        return SPOT_ERR_CANCELLED;
    }
    if (limit == 0 || spot_str_is_empty(query)) {
        return SPOT_OK;
    }
    uint64_t mask = 0;
    size_t query_cp = 0;
    const posting* smallest = NULL;
    int single_term = 1;
    for (size_t offset = 0; offset < query.len;) {
        if (space(query.data[offset])) {
            single_term = 0;
            ++offset;
            continue;
        }
        const spot_rune rune = spot_utf8_decode(query.data + offset, query.len - offset);
        const uint32_t cp = spot_utf8_fold_case(rune.cp);
        const posting* list = find_posting(index, cp);
        if (list == NULL || !list->occupied) {
            return SPOT_OK;
        }
        if (smallest == NULL || list->count < smallest->count) {
            smallest = list;
        }
        mask |= character_mask(cp);
        ++query_cp;
        offset += rune.size;
    }
    if (smallest == NULL) {
        return SPOT_OK;
    }
    const size_t mark_bytes = (index->count + 7u) / 8u;
    uint8_t* marks = (uint8_t*)calloc(mark_bytes == 0 ? 1 : mark_bytes, 1);
    if (marks == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    spot_status status = SPOT_OK;
    if (single_term) {
        size_t low = 0, high = index->sorted_count;
        while (low < high) {
            const size_t middle = low + (high - low) / 2;
            if (prefix_compare(row_name(index, index->sorted[middle], 1), query) < 0) {
                low = middle + 1;
            } else {
                high = middle;
            }
        }
        for (; low < index->sorted_count; ++low) {
            if (cancelled(cancel)) {
                status = SPOT_ERR_CANCELLED;
                goto done;
            }
            const uint32_t ordinal = index->sorted[low];
            if (prefix_compare(row_name(index, ordinal, 1), query) != 0) {
                break;
            }
            (void)mark_candidate(marks, ordinal);
            const file_row* row = &index->rows[ordinal];
            spot_file_match match = {.ordinal = ordinal};
            if (query.len == row->fold_length) {
                match.match = SPOT_MATCH_EXACT;
                match.quality = 1000;
            } else {
                const size_t extra = row->codepoints > query_cp ? row->codepoints - query_cp : 0;
                uint32_t penalty = (uint32_t)(120u * extra / row->codepoints);
                if (penalty > 80) {
                    penalty = 80;
                }
                match.match = SPOT_MATCH_PREFIX;
                match.quality = (uint16_t)(880u - penalty);
            }
            const spot_score_input score = {.match_quality = match.quality, .source = SPOT_SOURCE_INDEX};
            match.score = spot_scorer_score(&score, 0);
            offer(index, matches, count, limit, match);
        }
        /* No non-prefix (including path components, capped at 750) can exceed
         * quality 750; all direct prefix matches are >=800. */
        if (*count == limit) {
            goto sorted;
        }
    }
    for (size_t i = 0; i < smallest->count; ++i) {
        if (cancelled(cancel)) {
            status = SPOT_ERR_CANCELLED;
            goto done;
        }
        const uint32_t ordinal = smallest->rows[i];
        if ((index->rows[ordinal].mask & mask) != mask || !mark_candidate(marks, ordinal)) {
            continue;
        }
        const spot_file_match match = match_components(index, ordinal, query, query_cp, single_term);
        if (match.quality != 0) {
            offer(index, matches, count, limit, match);
        }
    }
    /* Path-component candidates: descend from every folder whose own name matches a term. */
    for (size_t offset = 0; offset < query.len;) {
        while (offset < query.len && space(query.data[offset])) {
            ++offset;
        }
        const size_t start = offset;
        while (offset < query.len && !space(query.data[offset])) {
            ++offset;
        }
        if (start == offset) {
            continue;
        }
        const spot_str term = spot_str_from(query.data + start, offset - start);
        const posting* rarest = NULL;
        for (size_t q = 0; q < term.len;) {
            const spot_rune rune = spot_utf8_decode(term.data + q, term.len - q);
            const posting* list = find_posting(index, spot_utf8_fold_case(rune.cp));
            if (list == NULL || !list->occupied) {
                rarest = NULL;
                break;
            }
            if (rarest == NULL || list->count < rarest->count) {
                rarest = list;
            }
            q += rune.size;
        }
        if (rarest == NULL) {
            continue;
        }
        const size_t term_cp = spot_utf8_codepoint_count(term.data, term.len);
        for (size_t i = 0; i < rarest->count; ++i) {
            if (cancelled(cancel)) {
                status = SPOT_ERR_CANCELLED;
                goto done;
            }
            const uint32_t folder = rarest->rows[i];
            const file_row* row = &index->rows[folder];
            if (row->kind != SPOT_ITEM_FOLDER || row->parent == SPOT_FILE_NO_PARENT) {
                continue;
            }
            const spot_str name = row_name(index, folder, 1);
            if (!subsequence_folded(term, name) ||
                match_text(term, term_cp, name, row->codepoints).kind == SPOT_MATCH_NONE) {
                continue;
            }
            for (uint32_t pos = index->tin[folder]; pos < index->tout[folder]; ++pos) {
                if (cancelled(cancel)) {
                    status = SPOT_ERR_CANCELLED;
                    goto done;
                }
                const uint32_t ordinal = index->euler[pos];
                if (!mark_candidate(marks, ordinal)) {
                    continue;
                }
                const spot_file_match match = match_components(index, ordinal, query, query_cp, single_term);
                if (match.quality != 0) {
                    offer(index, matches, count, limit, match);
                }
            }
        }
    }
sorted:
    /* Heap sort leaves the best result first; O(K log K), not O(matches log matches). */
    for (size_t remaining = *count; remaining > 1; --remaining) {
        const spot_file_match temp = matches[0];
        matches[0] = matches[remaining - 1];
        matches[remaining - 1] = temp;
        sift_down(index, matches, remaining - 1, 0);
    }
done:
    free(marks);
    if (status != SPOT_OK) {
        *count = 0;
    }
    return status;
}

spot_status spot_file_index_search(const spot_file_index* index, spot_str query, size_t limit,
                                   const spot_cancel_source* cancel, spot_file_match* matches, size_t* count) {
    if (query.len != 0 && query.data == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    int needs_fold = 0;
    for (size_t i = 0; i < query.len; ++i) {
        if (query.data[i] >= 'A' && query.data[i] <= 'Z') {
            needs_fold = 1;
            break;
        }
    }
    if (!needs_fold) {
        return search_folded(index, query, limit, cancel, matches, count);
    }
    char* folded = spot_str_dup(query);
    if (folded == NULL) {
        if (count != NULL) {
            *count = 0;
        }
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < query.len; ++i) {
        if (folded[i] >= 'A' && folded[i] <= 'Z') {
            folded[i] = (char)(folded[i] + ('a' - 'A'));
        }
    }
    const spot_status status = search_folded(index, spot_str_from(folded, query.len), limit, cancel, matches, count);
    free(folded);
    return status;
}

static int trailing_separator(spot_str text) {
    return text.len != 0 && (text.data[text.len - 1] == '\\' || text.data[text.len - 1] == '/');
}

spot_status spot_file_index_path(const spot_file_index* index, uint32_t ordinal, char* buffer, size_t capacity,
                                 size_t* required) {
    if (index == NULL || ordinal >= index->count || required == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    size_t length = 0;
    for (uint32_t row = ordinal; row != SPOT_FILE_NO_PARENT; row = index->rows[row].parent) {
        const uint32_t parent = index->rows[row].parent;
        length += index->rows[row].name_length;
        if (parent != SPOT_FILE_NO_PARENT && !trailing_separator(row_name(index, parent, 0))) {
            ++length;
        }
    }
    *required = length + 1;
    if (buffer == NULL || capacity < *required) {
        return SPOT_ERR_BUFFER_TOO_SMALL;
    }
    buffer[length] = '\0';
    for (uint32_t row = ordinal; row != SPOT_FILE_NO_PARENT; row = index->rows[row].parent) {
        const spot_str name = row_name(index, row, 0);
        length -= name.len;
        memcpy(buffer + length, name.data, name.len);
        const uint32_t parent = index->rows[row].parent;
        if (parent != SPOT_FILE_NO_PARENT && !trailing_separator(row_name(index, parent, 0))) {
            buffer[--length] = '\\';
        }
    }
    return SPOT_OK;
}

spot_status spot_file_index_save(const spot_file_index* index, const char* utf8_path,
                                 const spot_cancel_source* cancel) {
    if (index == NULL || !index->built || utf8_path == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    sqlite3* db = NULL;
    sqlite3_stmt* statement = NULL;
    spot_status status = SPOT_ERR_IO;
    if (sqlite3_open(utf8_path, &db) != SQLITE_OK ||
        sqlite3_exec(db,
                     "BEGIN; DROP TABLE IF EXISTS files; CREATE TABLE files(ordinal INTEGER PRIMARY KEY,"
                     "id INTEGER,parent INTEGER,kind INTEGER,name TEXT,fold TEXT); PRAGMA user_version=1;",
                     NULL, NULL, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(db, "INSERT INTO files VALUES(?,?,?,?,?,?);", -1, &statement, NULL) != SQLITE_OK) {
        goto done;
    }
    for (size_t i = 0; i < index->count; ++i) {
        if (cancelled(cancel)) {
            status = SPOT_ERR_CANCELLED;
            goto done;
        }
        const file_row* row = &index->rows[i];
        sqlite3_bind_int64(statement, 1, (sqlite3_int64)i);
        sqlite3_bind_int64(statement, 2, (sqlite3_int64)row->id);
        sqlite3_bind_int64(statement, 3, row->parent);
        sqlite3_bind_int(statement, 4, (int)row->kind);
        sqlite3_bind_text64(statement, 5, index->strings + row->name_offset, row->name_length, SQLITE_STATIC,
                            SQLITE_UTF8);
        sqlite3_bind_text64(statement, 6, index->strings + row->fold_offset, row->fold_length, SQLITE_STATIC,
                            SQLITE_UTF8);
        if (sqlite3_step(statement) != SQLITE_DONE) {
            goto done;
        }
        sqlite3_reset(statement);
    }
    if (sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK) {
        status = SPOT_OK;
    }
done:
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return status;
}

spot_status spot_file_index_load(const char* utf8_path, const spot_cancel_source* cancel, spot_file_index** out) {
    if (utf8_path == NULL || out == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    *out = NULL;
    sqlite3* db = NULL;
    sqlite3_stmt* statement = NULL;
    spot_file_index* index = spot_file_index_create();
    spot_status status = SPOT_ERR_PARSE;
    if (index == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    if (sqlite3_open_v2(utf8_path, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        status = SPOT_ERR_NOT_FOUND;
        goto done;
    }
    if (sqlite3_prepare_v2(db, "PRAGMA user_version;", -1, &statement, NULL) != SQLITE_OK ||
        sqlite3_step(statement) != SQLITE_ROW || sqlite3_column_int(statement, 0) != 1) {
        goto done;
    }
    sqlite3_finalize(statement);
    statement = NULL;
    if (sqlite3_prepare_v2(db, "SELECT ordinal,id,parent,kind,name,fold FROM files ORDER BY ordinal;", -1, &statement,
                           NULL) != SQLITE_OK) {
        goto done;
    }
    int step;
    while ((step = sqlite3_step(statement)) == SQLITE_ROW) {
        if (cancelled(cancel)) {
            status = SPOT_ERR_CANCELLED;
            goto done;
        }
        const sqlite3_int64 parent = sqlite3_column_int64(statement, 2);
        if (sqlite3_column_int64(statement, 0) != (sqlite3_int64)index->count || parent < 0 || parent > UINT32_MAX ||
            sqlite3_column_type(statement, 4) != SQLITE_TEXT || sqlite3_column_type(statement, 5) != SQLITE_TEXT) {
            goto done;
        }
        const spot_file_entry entry = {.id = (uint64_t)sqlite3_column_int64(statement, 1),
                                       .parent = (uint32_t)parent,
                                       .kind = (spot_item_kind)sqlite3_column_int(statement, 3),
                                       .name = spot_str_from((const char*)sqlite3_column_text(statement, 4),
                                                             (size_t)sqlite3_column_bytes(statement, 4)),
                                       .search_name = spot_str_from((const char*)sqlite3_column_text(statement, 5),
                                                                    (size_t)sqlite3_column_bytes(statement, 5))};
        const spot_status added = spot_file_index_add(index, &entry);
        if (added != SPOT_OK) {
            status = added == SPOT_ERR_INVALID_ARGUMENT ? SPOT_ERR_PARSE : added;
            goto done;
        }
    }
    if (step != SQLITE_DONE) {
        goto done;
    }
    status = spot_file_index_build(index, cancel);
    if (status == SPOT_OK) {
        *out = index;
        index = NULL;
    }
done:
    sqlite3_finalize(statement);
    sqlite3_close(db);
    spot_file_index_destroy(index);
    return status;
}
