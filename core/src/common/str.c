#include "spot/common/str.h"

#include <stdlib.h>

static unsigned char fold_byte(unsigned char c) {
    if (c >= (unsigned char)'A' && c <= (unsigned char)'Z') {
        return (unsigned char)(c + 32u);
    }
    return c;
}

int spot_str_eq(spot_str a, spot_str b) {
    if (a.len != b.len) {
        return 0;
    }
    if (a.len == 0) {
        return 1;
    }
    if (a.data == NULL || b.data == NULL) {
        return 0;
    }
    return memcmp(a.data, b.data, a.len) == 0;
}

int spot_str_eq_ascii_ci(spot_str a, spot_str b) {
    size_t i;

    if (a.len != b.len) {
        return 0;
    }
    if (a.len == 0) {
        return 1;
    }
    if (a.data == NULL || b.data == NULL) {
        return 0;
    }
    for (i = 0; i < a.len; ++i) {
        if (fold_byte((unsigned char)a.data[i]) != fold_byte((unsigned char)b.data[i])) {
            return 0;
        }
    }
    return 1;
}

size_t spot_str_hash_ascii_ci(spot_str s) {
    size_t hash = 5381u;
    size_t i;

    if (s.data == NULL) {
        return hash;
    }
    for (i = 0; i < s.len; ++i) {
        hash = ((hash << 5) + hash) ^ (size_t)fold_byte((unsigned char)s.data[i]);
    }
    return hash;
}

char* spot_str_dup(spot_str s) {
    char* copy;

    if (s.data == NULL || s.len == 0) {
        copy = (char*)malloc(1);
        if (copy != NULL) {
            copy[0] = '\0';
        }
        return copy;
    }
    copy = (char*)malloc(s.len + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s.data, s.len);
    copy[s.len] = '\0';
    return copy;
}
