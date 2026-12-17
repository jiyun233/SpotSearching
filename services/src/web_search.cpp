#include "spot/services/web_search.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <unordered_set>
#include <utility>

#include <yyjson.h>

#include "spot/common/log.h"
#include "spot/platform/file_catalog.h"
#include "spot/services/llm_json.h"

namespace spot::services {
namespace {

constexpr const char* kSummarySystemPrompt =
    "你是网页搜索摘要助手。用户会给出查询和带编号的网页结果（标题、站点、摘要片段）。"
    "请为每条结果生成一句简短摘要（不超过 60 字，使用用户查询的语言），只依据给出的片段，不要编造。"
    "只输出一个 JSON 数组，不要输出任何解释文字；每个元素形如 {\"n\": 结果编号, \"summary\": \"摘要\"}，"
    "编号必须是清单中存在的整数。";

constexpr std::string_view kFullWidthEquals = "\xEF\xBC\x9D"; /* ＝ */
constexpr std::string_view kFullWidthSpace = "\xE3\x80\x80";  /* 　 */

std::string_view SkipLeadingSpaces(std::string_view text) {
    for (;;) {
        if (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
            text.remove_prefix(1);
        } else if (text.starts_with(kFullWidthSpace)) {
            text.remove_prefix(kFullWidthSpace.size());
        } else {
            return text;
        }
    }
}

std::string_view Trim(std::string_view text) {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return text;
}

std::string TruncateUtf8(std::string_view text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) {
        return std::string(text);
    }
    std::size_t end = max_bytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
        --end;
    }
    return std::string(text.substr(0, end));
}

bool StartsWithAsciiCI(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

void AppendUtf8(std::uint32_t codepoint, std::string& out) {
    if (codepoint <= 0x7f) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7ff) {
        out.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else if (codepoint <= 0xffff) {
        out.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else if (codepoint <= 0x10ffff) {
        out.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    }
}

bool ValidCodepoint(std::uint32_t codepoint) {
    return codepoint <= 0x10ffff && !(codepoint >= 0xd800 && codepoint <= 0xdfff);
}

std::string DecodeXmlEntities(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] != '&') {
            out.push_back(text[i++]);
            continue;
        }
        const std::size_t semicolon = text.find(';', i + 1);
        if (semicolon == std::string_view::npos || semicolon - i > 12) {
            out.push_back(text[i++]);
            continue;
        }
        const std::string_view entity = text.substr(i + 1, semicolon - i - 1);
        bool decoded = true;
        std::uint32_t codepoint = 0;
        if (entity == "amp") {
            out.push_back('&');
        } else if (entity == "lt") {
            out.push_back('<');
        } else if (entity == "gt") {
            out.push_back('>');
        } else if (entity == "quot") {
            out.push_back('"');
        } else if (entity == "apos") {
            out.push_back('\'');
        } else if (entity == "nbsp") {
            out.push_back(' ');
        } else if (entity.size() > 1 && entity[0] == '#') {
            bool hex = entity.size() > 2 && (entity[1] == 'x' || entity[1] == 'X');
            const std::size_t start = hex ? 2 : 1;
            bool ok = start < entity.size();
            for (std::size_t j = start; j < entity.size() && ok; ++j) {
                const char ch = entity[j];
                std::uint32_t digit = 0;
                if (ch >= '0' && ch <= '9') {
                    digit = static_cast<std::uint32_t>(ch - '0');
                } else if (hex && ch >= 'a' && ch <= 'f') {
                    digit = static_cast<std::uint32_t>(ch - 'a' + 10);
                } else if (hex && ch >= 'A' && ch <= 'F') {
                    digit = static_cast<std::uint32_t>(ch - 'A' + 10);
                } else {
                    ok = false;
                    break;
                }
                codepoint = codepoint * (hex ? 16u : 10u) + digit;
                if (codepoint > 0x10ffff) {
                    ok = false;
                }
            }
            if (ok && ValidCodepoint(codepoint)) {
                AppendUtf8(codepoint, out);
            } else {
                decoded = false;
            }
        } else {
            decoded = false;
        }
        if (decoded) {
            i = semicolon + 1;
        } else {
            out.push_back(text[i++]);
        }
    }
    return out;
}

std::string StripHtmlTags(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool in_tag = false;
    for (const char ch : text) {
        if (ch == '<') {
            in_tag = true;
        } else if (ch == '>') {
            in_tag = false;
        } else if (!in_tag) {
            out.push_back(ch);
        }
    }
    std::string collapsed;
    collapsed.reserve(out.size());
    bool space = false;
    for (const char ch : out) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            space = true;
            continue;
        }
        if (space && !collapsed.empty()) {
            collapsed.push_back(' ');
        }
        space = false;
        collapsed.push_back(ch);
    }
    return collapsed;
}

std::string CleanText(std::string_view raw, std::size_t max_bytes) {
    std::string_view text = Trim(raw);
    if (text.starts_with("<![CDATA[")) {
        text.remove_prefix(9);
        const std::size_t end = text.find("]]>");
        if (end != std::string_view::npos) {
            text = text.substr(0, end);
        }
    }
    const std::string decoded = DecodeXmlEntities(text);
    const std::string plain = StripHtmlTags(decoded);
    return TruncateUtf8(Trim(plain), max_bytes);
}

bool ExtractTag(std::string_view block, std::string_view tag, std::string& out) {
    std::string open = "<";
    open += tag;
    std::size_t start = block.find(open);
    if (start == std::string_view::npos) {
        return false;
    }
    start += open.size();
    if (start < block.size() && block[start] != '>' && !std::isspace(static_cast<unsigned char>(block[start]))) {
        return false;
    }
    const std::size_t content_start = block.find('>', start);
    if (content_start == std::string_view::npos) {
        return false;
    }
    std::string close = "</";
    close += tag;
    close += ">";
    const std::size_t content_end = block.find(close, content_start + 1);
    if (content_end == std::string_view::npos) {
        return false;
    }
    out = CleanText(block.substr(content_start + 1, content_end - content_start - 1), 512);
    return true;
}

bool IsValidHttpUrl(std::string_view url) {
    if (!StartsWithAsciiCI(url, "http://") && !StartsWithAsciiCI(url, "https://")) {
        return false;
    }
    const std::size_t scheme = url.find("://");
    if (scheme == std::string_view::npos || scheme + 3 >= url.size()) {
        return false;
    }
    for (const char ch : url) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte <= 0x20 || byte == 0x7f || ch == '"' || ch == '<' || ch == '>') {
            return false;
        }
    }
    return true;
}

std::string_view ExtractJsonArray(std::string_view text) {
    const std::size_t open = text.find('[');
    const std::size_t close = text.rfind(']');
    if (open == std::string_view::npos || close == std::string_view::npos || close <= open) {
        return {};
    }
    return text.substr(open, close - open + 1);
}

} // namespace

std::string UrlEncodeWebQuery(std::string_view query) {
    std::string encoded;
    encoded.reserve(query.size() * 2);
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (const char ch : query) {
        const auto byte = static_cast<unsigned char>(ch);
        const bool unreserved = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
                                (byte >= '0' && byte <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~';
        if (unreserved) {
            encoded.push_back(ch);
        } else {
            encoded.push_back('%');
            encoded.push_back(kHex[byte >> 4]);
            encoded.push_back(kHex[byte & 0x0f]);
        }
    }
    return encoded;
}

std::string SiteNameFromUrl(std::string_view url) {
    if (!IsValidHttpUrl(url)) {
        return {};
    }
    const std::size_t scheme = url.find("://");
    std::size_t start = scheme + 3;
    std::size_t end = url.find_first_of("/?#", start);
    if (end == std::string_view::npos) {
        end = url.size();
    }
    std::string_view authority = url.substr(start, end - start);
    const std::size_t at = authority.rfind('@');
    if (at != std::string_view::npos) {
        authority.remove_prefix(at + 1);
    }
    if (!authority.empty() && authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) {
            return {};
        }
        authority = authority.substr(0, close + 1);
    } else {
        const std::size_t colon = authority.find(':');
        if (colon != std::string_view::npos) {
            authority = authority.substr(0, colon);
        }
    }
    std::string site;
    site.reserve(authority.size());
    for (const char ch : authority) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte <= 0x20 || byte == 0x7f || ch == '/' || ch == '\\') {
            return {};
        }
        site.push_back(static_cast<char>(std::tolower(byte)));
    }
    if (site.starts_with("www.")) {
        site.erase(0, 4);
    }
    return site;
}

spot_status ParseBingRssResults(std::string_view xml, std::size_t limit, const interop::CancelSource& cancel,
                                std::vector<WebSearchResult>& out) {
    out.clear();
    if (xml.empty() || xml.find("<rss") == std::string_view::npos) {
        return SPOT_ERR_PARSE;
    }
    if (limit == 0) {
        return SPOT_OK;
    }

    std::unordered_set<std::string> seen;
    std::size_t position = 0;
    while (out.size() < limit) {
        if (cancel.cancelled()) {
            out.clear();
            return SPOT_ERR_CANCELLED;
        }
        const std::size_t item = xml.find("<item", position);
        if (item == std::string_view::npos) {
            break;
        }
        std::size_t after = item + 5;
        if (after >= xml.size() || (xml[after] != '>' && !std::isspace(static_cast<unsigned char>(xml[after])))) {
            position = after;
            continue;
        }
        const std::size_t open_end = xml.find('>', after);
        if (open_end == std::string_view::npos) {
            break;
        }
        const std::size_t item_end = xml.find("</item>", open_end + 1);
        if (item_end == std::string_view::npos) {
            break;
        }
        const std::string_view block = xml.substr(open_end + 1, item_end - open_end - 1);
        position = item_end + 7;

        std::string title;
        std::string link;
        std::string description;
        ExtractTag(block, "title", title);
        if (!ExtractTag(block, "link", link)) {
            continue;
        }
        link = std::string(Trim(link));
        if (!IsValidHttpUrl(link)) {
            continue;
        }
        ExtractTag(block, "description", description);
        std::string site = SiteNameFromUrl(link);
        if (site.empty()) {
            continue;
        }
        std::string key = link;
        for (char& ch : key) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
        if (!seen.insert(key).second) {
            continue;
        }
        WebSearchResult result;
        result.title = title.empty() ? site : std::move(title);
        result.url = std::move(link);
        result.site = std::move(site);
        result.snippet = std::move(description);
        out.push_back(std::move(result));
    }
    return SPOT_OK;
}

BingRssWebSearchProvider::BingRssWebSearchProvider(std::shared_ptr<platform::HttpClient> http, std::string endpoint)
    : http_(std::move(http)), endpoint_(endpoint.empty() ? std::string{kDefaultBingRssEndpoint} : std::move(endpoint)) {
}

spot_status BingRssWebSearchProvider::Search(std::string_view query, const WebSearchOptions& options,
                                             const interop::CancelSource& cancel, std::vector<WebSearchResult>& out) {
    out.clear();
    if (Trim(query).empty()) {
        return SPOT_OK;
    }
    if (http_ == nullptr) {
        return SPOT_ERR_INTERNAL;
    }
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }

    platform::HttpRequest request;
    request.method = "GET";
    request.url = endpoint_ + UrlEncodeWebQuery(query);
    request.timeout = options.timeout;
    request.headers.emplace_back("Accept", "application/rss+xml, application/xml, text/xml");
    const platform::HttpResponse response = http_->Send(request, &cancel);
    if (response.status == SPOT_ERR_CANCELLED || cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    if (response.status != SPOT_OK) {
        return response.status;
    }
    if (response.http_status < 200 || response.http_status >= 300) {
        SPOT_LOG_WARN("web search rejected: http %d", response.http_status);
        return SPOT_ERR_IO;
    }
    return ParseBingRssResults(response.body, options.max_results == 0 ? 5 : options.max_results, cancel, out);
}

std::vector<AiMessage> BuildWebSummaryMessages(std::string_view query, const std::vector<WebSearchResult>& results) {
    std::vector<AiMessage> messages;
    if (results.empty() || Trim(query).empty()) {
        return messages;
    }
    std::string user = "用户查询：";
    user += Trim(query);
    user += "\n\n网页结果：\n";
    for (std::size_t i = 0; i < results.size(); ++i) {
        const WebSearchResult& result = results[i];
        user += std::to_string(i + 1);
        user += " | ";
        user += result.title;
        user += " | ";
        user += result.site;
        user += " | ";
        user += result.snippet;
        user += '\n';
    }
    messages.push_back(AiMessage{.role = "system", .content = std::string{kSummarySystemPrompt}});
    messages.push_back(AiMessage{.role = "user", .content = std::move(user)});
    return messages;
}

spot_status ParseWebSummaryReply(std::string_view reply, std::size_t result_count, std::vector<std::string>& out) {
    out.assign(result_count, std::string{});
    if (result_count == 0) {
        return SPOT_ERR_PARSE;
    }
    const std::string_view array_text = ExtractJsonArray(reply);
    if (array_text.empty()) {
        return SPOT_ERR_PARSE;
    }
    LlmJsonReader reader(array_text);
    yyjson_val* root = reader.root();
    if (!yyjson_is_arr(root)) {
        return SPOT_ERR_PARSE;
    }

    bool any = false;
    const std::size_t count = yyjson_arr_size(root);
    for (std::size_t position = 0; position < count; ++position) {
        yyjson_val* item = yyjson_arr_get(root, position);
        std::size_t index = 0;
        std::string summary;
        if (yyjson_is_str(item)) {
            index = position;
            summary.assign(yyjson_get_str(item), yyjson_get_len(item));
        } else if (yyjson_is_obj(item)) {
            yyjson_val* number = nullptr;
            for (const char* key : {"n", "id", "index"}) {
                number = yyjson_obj_get(item, key);
                if (number != nullptr && yyjson_is_num(number)) {
                    break;
                }
            }
            if (number == nullptr || !yyjson_is_num(number)) {
                continue;
            }
            const double raw = yyjson_get_num(number);
            if (raw < 1.0 || raw > static_cast<double>(result_count)) {
                continue;
            }
            index = static_cast<std::size_t>(raw) - 1;
            yyjson_val* text = nullptr;
            for (const char* key : {"summary", "sum", "text"}) {
                text = yyjson_obj_get(item, key);
                if (text != nullptr && yyjson_is_str(text)) {
                    break;
                }
            }
            if (text == nullptr || !yyjson_is_str(text)) {
                continue;
            }
            summary.assign(yyjson_get_str(text), yyjson_get_len(text));
        } else {
            continue;
        }
        summary = TruncateUtf8(Trim(summary), 240);
        if (summary.empty() || !out[index].empty()) {
            continue;
        }
        out[index] = std::move(summary);
        any = true;
    }
    return any ? SPOT_OK : SPOT_ERR_PARSE;
}

SearchItem MakeWebSearchItem(const WebSearchResult& result, std::string_view summary, std::size_t rank) {
    constexpr std::uint32_t kWebSearchBaseScore = 480;
    SearchItem item;
    item.id = platform::StablePathId(result.url);
    if (item.id == 0) {
        item.id = 1;
    }
    item.kind = SPOT_ITEM_WEB;
    item.source = SPOT_SOURCE_WEB;
    item.match = SPOT_MATCH_NONE;
    const std::uint32_t penalty = static_cast<std::uint32_t>(std::min<std::size_t>(rank, 60) * 4);
    item.score = kWebSearchBaseScore > penalty ? kWebSearchBaseScore - penalty : 200u;
    item.title = result.title.empty() ? (result.site.empty() ? result.url : result.site) : result.title;
    item.target = result.url;
    item.subtitle = result.site.empty() ? SiteNameFromUrl(result.url) : result.site;
    if (!summary.empty()) {
        if (!item.subtitle.empty()) {
            item.subtitle += " · ";
        }
        item.subtitle += summary;
    }
    return item;
}

WebSearchService::WebSearchService(std::shared_ptr<WebSearchProvider> provider, AiService* ai, WebSearchOptions options)
    : provider_(std::move(provider)), ai_(ai), options_(options) {}

bool IsLocalCommandQuery(std::string_view query) {
    query = SkipLeadingSpaces(query);
    if (query.starts_with("=") || query.starts_with(kFullWidthEquals)) {
        return true;
    }
    constexpr std::string_view kCalc = "calc";
    if (query.size() < kCalc.size()) {
        return false;
    }
    for (std::size_t index = 0; index < kCalc.size(); ++index) {
        char ch = query[index];
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
        if (ch != kCalc[index]) {
            return false;
        }
    }
    const std::string_view rest = query.substr(kCalc.size());
    return rest.empty() || rest.front() == ' ' || rest.front() == '\t' || rest.starts_with(kFullWidthSpace);
}

spot_status WebSearchService::Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                                     std::vector<SearchItem>& out) {
    out.clear();
    if (!enabled_.load() || !provider_) {
        return SPOT_ERR_UNSUPPORTED;
    }
    if (Trim(query).empty() || limit == 0 || IsLocalCommandQuery(query)) {
        return SPOT_OK;
    }
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }

    WebSearchOptions options = options_;
    if (options.max_results == 0) {
        options.max_results = 5;
    }
    const std::size_t effective_limit = std::min(limit, options.max_results);
    options.max_results = effective_limit;

    std::vector<WebSearchResult> results;
    const spot_status status = provider_->Search(query, options, cancel, results);
    if (status != SPOT_OK) {
        return status;
    }
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    if (results.size() > effective_limit) {
        results.resize(effective_limit);
    }
    if (results.empty()) {
        return SPOT_OK;
    }

    std::vector<std::string> summaries;
    if (summary_enabled_.load() && ai_ != nullptr && ai_->enabled()) {
        AiProvider* provider = ai_->Active();
        if (provider != nullptr && provider->Supports(AiCapability::Chat)) {
            AiChatRequest request;
            request.messages = BuildWebSummaryMessages(query, results);
            request.temperature = 0.2;
            request.max_tokens = 600;
            request.timeout = options.timeout;
            if (!request.messages.empty()) {
                const AiChatResult reply = ai_->Chat(request, cancel);
                if (reply.status == SPOT_ERR_CANCELLED) {
                    return SPOT_ERR_CANCELLED;
                }
                if (reply.status == SPOT_OK && ParseWebSummaryReply(reply.text, results.size(), summaries) != SPOT_OK) {
                    SPOT_LOG_WARN("web search summary reply had no usable summaries");
                }
            }
        }
    }

    out.reserve(results.size());
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (cancel.cancelled()) {
            out.clear();
            return SPOT_ERR_CANCELLED;
        }
        if (!IsValidHttpUrl(results[i].url)) {
            continue;
        }
        const std::string_view summary = i < summaries.size() ? std::string_view{summaries[i]} : std::string_view{};
        out.push_back(MakeWebSearchItem(results[i], summary, out.size()));
    }
    return SPOT_OK;
}

} // namespace spot::services
