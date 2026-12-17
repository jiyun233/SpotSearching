#include "spot/plugin/plugin_api.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/*
 * 演示用计算器插件：
 *   - 只声明 SearchSource 能力，只使用 C 标准库与公开 SDK 头文件；
 *   - 查询以 "="（或全角 "＝"）、"calc " 开头时计算四则运算（支持括号、负号与小数），
 *     返回一条可直接看到的命令结果，便于在视频/演示中展示插件通路；
 *   - 没有前缀时立即返回，不做任何 I/O。
 */

typedef struct expression_parser {
    const char* cursor;
    int ok;
} expression_parser;

static const spot_plugin_host_api* g_host = NULL;

static int IsFullWidthSpace(const char* text) {
    return text[0] != '\0' && text[1] != '\0' && text[2] != '\0' && (unsigned char)text[0] == 0xE3 &&
           (unsigned char)text[1] == 0x80 && (unsigned char)text[2] == 0x80;
}

static const char* SkipSpaces(const char* text) {
    for (;;) {
        if (*text == ' ' || *text == '\t') {
            ++text;
            continue;
        }
        if (IsFullWidthSpace(text)) {
            text += 3;
            continue;
        }
        return text;
    }
}

static int IsFullWidthEquals(const char* text) {
    return text[0] != '\0' && text[1] != '\0' && text[2] != '\0' && (unsigned char)text[0] == 0xEF &&
           (unsigned char)text[1] == 0xBC && (unsigned char)text[2] == 0x9D;
}

/* 把中文输入法常见的全角数字/运算符折叠成 ASCII；含其他字符时返回 0。 */
static int NormalizeExpression(const char* input, char* out, size_t size) {
    size_t written = 0;

    while (*input != '\0') {
        char mapped = '\0';
        size_t consumed = 1;
        const unsigned char first = (unsigned char)input[0];

        if (first < 0x80) {
            mapped = *input;
        } else if (first == 0xEF && input[1] != '\0' && input[2] != '\0') {
            const unsigned char second = (unsigned char)input[1];
            const unsigned char third = (unsigned char)input[2];
            consumed = 3;
            if (second == 0xBC) {
                switch (third) {
                case 0x9D:
                    mapped = '=';
                    break;
                case 0x8B:
                    mapped = '+';
                    break;
                case 0x8D:
                    mapped = '-';
                    break;
                case 0x8A:
                    mapped = '*';
                    break;
                case 0x8F:
                    mapped = '/';
                    break;
                case 0x88:
                    mapped = '(';
                    break;
                case 0x89:
                    mapped = ')';
                    break;
                case 0x8E:
                    mapped = '.';
                    break;
                default:
                    if (third >= 0x90 && third <= 0x99) {
                        mapped = (char)('0' + (third - 0x90));
                    }
                    break;
                }
            }
        } else if (first == 0xE3 && input[1] != '\0' && input[2] != '\0' && (unsigned char)input[1] == 0x80 &&
                   (unsigned char)input[2] == 0x80) {
            consumed = 3;
            mapped = ' ';
        }
        if (mapped == '\0' || written + 1 >= size) {
            return 0;
        }
        out[written++] = mapped;
        input += consumed;
    }
    out[written] = '\0';
    return 1;
}

static int StartsWithIgnoreCase(const char* text, const char* prefix) {
    while (*prefix != '\0') {
        char left = *text++;
        char right = *prefix++;
        if (left >= 'A' && left <= 'Z') {
            left = (char)(left - 'A' + 'a');
        }
        if (right >= 'A' && right <= 'Z') {
            right = (char)(right - 'A' + 'a');
        }
        if (left != right) {
            return 0;
        }
    }
    return 1;
}

static double ParseExpression(expression_parser* parser);

static double ParseNumber(expression_parser* parser) {
    const char* cursor = SkipSpaces(parser->cursor);
    double value = 0.0;
    int digits = 0;

    while (*cursor >= '0' && *cursor <= '9') {
        value = value * 10.0 + (double)(*cursor - '0');
        ++cursor;
        ++digits;
    }
    if (*cursor == '.') {
        double scale = 0.1;
        ++cursor;
        while (*cursor >= '0' && *cursor <= '9') {
            value += (double)(*cursor - '0') * scale;
            scale *= 0.1;
            ++cursor;
            ++digits;
        }
    }
    parser->cursor = cursor;
    if (digits == 0) {
        parser->ok = 0;
    }
    return value;
}

static double ParseFactor(expression_parser* parser) {
    const char* cursor = SkipSpaces(parser->cursor);

    if (*cursor == '+' || *cursor == '-') {
        const char sign = *cursor;
        parser->cursor = cursor + 1;
        const double value = ParseFactor(parser);
        return sign == '-' ? -value : value;
    }
    if (*cursor == '(') {
        parser->cursor = cursor + 1;
        const double value = ParseExpression(parser);
        const char* close = SkipSpaces(parser->cursor);
        if (*close == ')') {
            parser->cursor = close + 1;
        } else {
            parser->ok = 0;
        }
        return value;
    }
    return ParseNumber(parser);
}

static double ParseTerm(expression_parser* parser) {
    double value = ParseFactor(parser);

    for (;;) {
        const char* cursor = SkipSpaces(parser->cursor);
        const char op = *cursor;
        if (op != '*' && op != '/') {
            return value;
        }
        parser->cursor = cursor + 1;
        const double rhs = ParseFactor(parser);
        if (op == '*') {
            value *= rhs;
        } else if (rhs == 0.0) {
            parser->ok = 0;
            return value;
        } else {
            value /= rhs;
        }
    }
}

static double ParseExpression(expression_parser* parser) {
    double value = ParseTerm(parser);

    for (;;) {
        const char* cursor = SkipSpaces(parser->cursor);
        const char op = *cursor;
        if (op != '+' && op != '-') {
            return value;
        }
        parser->cursor = cursor + 1;
        const double rhs = ParseTerm(parser);
        value = op == '+' ? value + rhs : value - rhs;
    }
}

static void FormatNumber(double value, char* out, size_t size) {
    if (value == (double)(long long)value) {
        (void)snprintf(out, size, "%lld", (long long)value);
    } else {
        (void)snprintf(out, size, "%.6g", value);
    }
}

static int calculator_get_metadata(spot_plugin_metadata* out) {
    if (out == NULL) {
        return 1;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->abi_version = SPOT_PLUGIN_ABI_VERSION;
    (void)snprintf(out->id, sizeof(out->id), "%s", "demo-calculator");
    (void)snprintf(out->name, sizeof(out->name), "%s", "演示计算器");
    (void)snprintf(out->version, sizeof(out->version), "%s", "1.0.0");
    out->capabilities = SPOT_PLUGIN_CAP_SEARCH_SOURCE;
    return 0;
}

static int calculator_initialize(const spot_plugin_host_api* host) {
    if (host == NULL || host->struct_size < sizeof(spot_plugin_host_api) ||
        host->abi_version != SPOT_PLUGIN_ABI_VERSION || host->emit_result == NULL) {
        return 1;
    }
    g_host = host;
    if (host->log != NULL) {
        host->log(host->context, SPOT_PLUGIN_LOG_INFO, "demo-calculator initialized");
    }
    return 0;
}

static void calculator_shutdown(void) {
    if (g_host != NULL && g_host->log != NULL) {
        g_host->log(g_host->context, SPOT_PLUGIN_LOG_INFO, "demo-calculator shutdown");
    }
    g_host = NULL;
}

static int calculator_search(const char* query_utf8, uint32_t max_results, const spot_plugin_host_api* host) {
    if (host == NULL || host->emit_result == NULL || max_results == 0 ||
        (host->granted_capabilities & SPOT_PLUGIN_CAP_SEARCH_SOURCE) == 0) {
        return 0;
    }

    const char* expression = SkipSpaces(query_utf8 != NULL ? query_utf8 : "");
    if (*expression == '=') {
        expression = SkipSpaces(expression + 1);
    } else if (IsFullWidthEquals(expression)) {
        expression = SkipSpaces(expression + 3);
    } else if (StartsWithIgnoreCase(expression, "calc")) {
        const char* rest = expression + 4;
        if (*rest != '\0' && *rest != ' ' && *rest != '\t' && !IsFullWidthSpace(rest)) {
            return 0;
        }
        expression = SkipSpaces(rest);
    } else {
        return 0;
    }

    char normalized[121];
    if (!NormalizeExpression(expression, normalized, sizeof(normalized))) {
        return 0;
    }
    const char* parsed = SkipSpaces(normalized);
    if (*parsed == '\0') {
        return 0;
    }

    expression_parser parser = {.cursor = parsed, .ok = 1};
    const double value = ParseExpression(&parser);
    if (!parser.ok || !isfinite(value) || *SkipSpaces(parser.cursor) != '\0') {
        return 0;
    }

    char expression_text[81];
    const size_t length = strlen(parsed) < sizeof(expression_text) - 1 ? strlen(parsed) : sizeof(expression_text) - 1;
    memcpy(expression_text, parsed, length);
    expression_text[length] = '\0';

    char value_text[32];
    FormatNumber(value, value_text, sizeof(value_text));

    char title[128];
    (void)snprintf(title, sizeof(title), "%s = %s", expression_text, value_text);

    spot_plugin_search_result result;
    result.title = title;
    result.subtitle = "演示插件 · 计算器";
    result.target = "calc.exe";
    result.score = 900;
    result.kind = SPOT_PLUGIN_KIND_COMMAND;
    (void)host->emit_result(host->context, &result);
    return 0;
}

static const spot_plugin_export g_export = {
    .struct_size = (uint32_t)sizeof(spot_plugin_export),
    .abi_version = SPOT_PLUGIN_ABI_VERSION,
    .get_metadata = calculator_get_metadata,
    .initialize = calculator_initialize,
    .shutdown = calculator_shutdown,
    .search = calculator_search,
};

SPOT_PLUGIN_API const spot_plugin_export* spot_plugin_entry(uint32_t host_abi_version) {
    if (host_abi_version != SPOT_PLUGIN_ABI_VERSION) {
        return NULL;
    }
    return &g_export;
}
