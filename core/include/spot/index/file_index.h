#ifndef SPOT_INDEX_FILE_INDEX_H
#define SPOT_INDEX_FILE_INDEX_H

#include "spot/search/result.h"
#include "spot/scheduler/thread_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SPOT_FILE_NO_PARENT UINT32_MAX

typedef struct spot_file_index spot_file_index;

/* Immutable after build. Roots contain an absolute path and are not searchable.
 * Other rows contain a basename and an earlier parent ordinal. Strings are copied.
 * search_name is the platform-normalized name; empty means ASCII-fold name. */
typedef struct spot_file_entry {
    uint64_t id;
    uint32_t parent;
    spot_item_kind kind;
    spot_str name;
    spot_str search_name;
} spot_file_entry;

typedef struct spot_file_match {
    uint32_t ordinal;
    spot_match_kind match;
    uint16_t quality;
    uint32_t score;
} spot_file_match;

spot_file_index* spot_file_index_create(void);
void spot_file_index_destroy(spot_file_index* index);
spot_status spot_file_index_add(spot_file_index* index, const spot_file_entry* entry);
spot_status spot_file_index_build(spot_file_index* index, const spot_cancel_source* cancel);
size_t spot_file_index_count(const spot_file_index* index);
size_t spot_file_index_memory_bytes(const spot_file_index* index);
spot_status spot_file_index_get(const spot_file_index* index, uint32_t ordinal, spot_file_entry* out);

/* Caller-owned Top-K buffer; no file access and no per-candidate allocations.
 * query must use the same platform normalization as search_name. Space-separated
 * terms are ANDed. Cancellation clears count; a built index supports concurrent reads. */
spot_status spot_file_index_search(const spot_file_index* index, spot_str query, size_t limit,
                                   const spot_cancel_source* cancel, spot_file_match* matches, size_t* count);

/* required includes the terminating NUL; buffer may be NULL to measure. */
spot_status spot_file_index_path(const spot_file_index* index, uint32_t ordinal, char* buffer, size_t capacity,
                                 size_t* required);

/* Private, versioned SQLite snapshot. Save writes the given path; caller supplies
 * a temporary path and atomically replaces its live cache only after success. */
spot_status spot_file_index_save(const spot_file_index* index, const char* utf8_path, const spot_cancel_source* cancel);
spot_status spot_file_index_load(const char* utf8_path, const spot_cancel_source* cancel, spot_file_index** out);

#ifdef __cplusplus
}
#endif
#endif
