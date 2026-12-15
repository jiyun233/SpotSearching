#include "spot/common/utf8.h"

typedef struct spot_casefold_entry {
    uint32_t from;
    uint32_t to;
} spot_casefold_entry;

#include "utf8_casefold_table.inc"

spot_rune spot_utf8_decode(const char* data, size_t len) {
    spot_rune rune;
    unsigned char c0;
    uint32_t min_cp;
    size_t need;
    size_t i;
    uint32_t cp;

    rune.cp = 0xFFFDu;
    rune.size = 1;
    if (data == NULL || len == 0) {
        return rune;
    }

    c0 = (unsigned char)data[0];
    if (c0 < 0x80u) {
        rune.cp = (uint32_t)c0;
        return rune;
    }

    if ((c0 & 0xE0u) == 0xC0u) {
        need = 2;
        cp = (uint32_t)(c0 & 0x1Fu);
        min_cp = 0x80u;
    } else if ((c0 & 0xF0u) == 0xE0u) {
        need = 3;
        cp = (uint32_t)(c0 & 0x0Fu);
        min_cp = 0x800u;
    } else if ((c0 & 0xF8u) == 0xF0u) {
        need = 4;
        cp = (uint32_t)(c0 & 0x07u);
        min_cp = 0x10000u;
    } else {
        return rune;
    }

    if (len < need) {
        return rune;
    }
    for (i = 1; i < need; ++i) {
        unsigned char ci = (unsigned char)data[i];
        if ((ci & 0xC0u) != 0x80u) {
            return rune;
        }
        cp = (cp << 6) | (uint32_t)(ci & 0x3Fu);
    }

    /* 拒绝过长编码、代理区与超出 Unicode 范围的码点。 */
    if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return rune;
    }

    rune.cp = cp;
    rune.size = need;
    return rune;
}

size_t spot_utf8_codepoint_count(const char* data, size_t len) {
    size_t count = 0;
    size_t i = 0;

    if (data == NULL) {
        return 0;
    }
    while (i < len) {
        spot_rune rune = spot_utf8_decode(data + i, len - i);
        i += rune.size;
        ++count;
    }
    return count;
}

static uint32_t fold_ascii_cp(uint32_t cp) {
    if (cp >= (uint32_t)'A' && cp <= (uint32_t)'Z') {
        return cp + 32u;
    }
    return cp;
}

uint32_t spot_utf8_fold_case(uint32_t cp) {
    size_t low = 0;
    size_t high = sizeof(kCaseFoldTable) / sizeof(kCaseFoldTable[0]);

    if (cp < 0x80u) {
        return fold_ascii_cp(cp);
    }
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if (kCaseFoldTable[middle].from < cp) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    if (low < sizeof(kCaseFoldTable) / sizeof(kCaseFoldTable[0]) && kCaseFoldTable[low].from == cp) {
        return kCaseFoldTable[low].to;
    }
    return cp;
}

int spot_utf8_is_ascii_alnum(uint32_t cp) {
    if (cp >= (uint32_t)'0' && cp <= (uint32_t)'9') {
        return 1;
    }
    if (cp >= (uint32_t)'a' && cp <= (uint32_t)'z') {
        return 1;
    }
    if (cp >= (uint32_t)'A' && cp <= (uint32_t)'Z') {
        return 1;
    }
    return 0;
}

int spot_utf8_is_separator(uint32_t cp) {
    if (cp < 0x80u) {
        return !spot_utf8_is_ascii_alnum(cp);
    }
    /* 常见 CJK 空白、标点与全角符号，视为单词边界。 */
    if (cp == 0x3000u) {
        return 1;
    }
    if (cp >= 0x3001u && cp <= 0x303Fu) {
        return 1;
    }
    if ((cp >= 0x2010u && cp <= 0x2015u) || (cp >= 0x2018u && cp <= 0x201Fu)) {
        return 1;
    }
    if (cp == 0xFF0Cu || cp == 0x3002u || cp == 0xFF1Au || cp == 0xFF1Bu) {
        return 1;
    }
    if (cp >= 0xFF01u && cp <= 0xFF0Fu) {
        return 1;
    }
    if (cp >= 0xFF1Au && cp <= 0xFF20u) {
        return 1;
    }
    if (cp >= 0xFF3Bu && cp <= 0xFF40u) {
        return 1;
    }
    if (cp >= 0xFF5Bu && cp <= 0xFF65u) {
        return 1;
    }
    return 0;
}
