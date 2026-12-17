#include "spot/services/semantic_search.h"

#include <yyjson.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "spot/common/log.h"
#include "spot/platform/file_catalog.h"
#include "spot/services/llm_json.h"

namespace spot::services {
namespace {

/* 中文输入法常产生全角问号与全角空格；前缀为 "?" 时一并接受。 */
constexpr std::string_view kFullWidthQuestionMark = "\xEF\xBC\x9F"; /* ？ */
constexpr std::string_view kFullWidthSpace = "\xE3\x80\x80";        /* 　 */

constexpr std::string_view kSystemPrompt =
    "你是本地文件搜索助手。用户给出一段自然语言描述，以及一份带编号的候选清单（文件与已安装应用）。"
    "请只依据清单判断哪些条目符合描述，按相关度从高到低排序。"
    "只输出一个 JSON 数组，不要输出任何解释文字。数组每个元素形如 {\"n\": 候选编号, \"why\": \"不超过 20 字的理由\"}。"
    "编号必须是清单中存在的整数；没有符合的条目时输出空数组 []。";

/* 截掉 ```json 之类围栏，并截取第一个 '[' 到最后一个 ']'。 */
std::string_view ExtractJsonArray(std::string_view text) {
    const std::size_t open = text.find('[');
    const std::size_t close = text.rfind(']');
    if (open == std::string_view::npos || close == std::string_view::npos || close <= open) {
        return {};
    }
    return text.substr(open, close - open + 1);
}

bool ReadLabel(yyjson_val* item, std::uint32_t& label) {
    if (yyjson_is_num(item)) {
        const double raw = yyjson_get_num(item);
        if (raw < 1.0 || raw > 65535.0) {
            return false;
        }
        label = static_cast<std::uint32_t>(raw);
        return true;
    }
    if (!yyjson_is_obj(item)) {
        return false;
    }
    for (const char* key : {"n", "id", "index", "file"}) {
        yyjson_val* value = yyjson_obj_get(item, key);
        if (value != nullptr && yyjson_is_num(value)) {
            const double raw = yyjson_get_num(value);
            if (raw < 1.0 || raw > 65535.0) {
                return false;
            }
            label = static_cast<std::uint32_t>(raw);
            return true;
        }
    }
    return false;
}

void AppendCandidates(SemanticContext& context, const std::vector<FileCandidate>& files) {
    context.candidates.reserve(files.size());
    for (const FileCandidate& file : files) {
        SemanticCandidate candidate;
        candidate.label = static_cast<std::uint32_t>(context.candidates.size() + 1);
        candidate.id = file.id;
        candidate.kind = file.kind;
        candidate.score = file.score;
        candidate.name = file.name;
        candidate.path = file.path;
        context.candidates.push_back(std::move(candidate));
    }
}

} // namespace

SemanticContext BuildSemanticContext(std::string_view query, const std::vector<FileCandidate>& files,
                                     const std::vector<DiscoveredApp>& apps, bool include_apps) {
    SemanticContext context;
    context.query = std::string(query);
    AppendCandidates(context, files);

    if (include_apps) {
        for (const DiscoveredApp& app : apps) {
            SemanticCandidate candidate;
            candidate.label = static_cast<std::uint32_t>(context.candidates.size() + 1);
            candidate.kind = SPOT_ITEM_APP;
            candidate.name = app.title;
            candidate.path = app.target;
            context.candidates.push_back(std::move(candidate));
        }
    }
    return context;
}

std::vector<AiMessage> BuildSemanticMessages(const SemanticContext& context, const SemanticOptions& options) {
    std::vector<AiMessage> messages;
    if (context.candidates.empty() || context.query.empty()) {
        return messages;
    }

    std::string user = "用户描述：";
    user += context.query;
    user += "\n\n候选清单（编号 | 类型 | 名称 | 路径）：\n";
    for (const SemanticCandidate& candidate : context.candidates) {
        user += std::to_string(candidate.label);
        user += " | ";
        user += candidate.kind == SPOT_ITEM_APP ? "应用" : (candidate.kind == SPOT_ITEM_FOLDER ? "文件夹" : "文件");
        user += " | ";
        user += candidate.name;
        user += " | ";
        user += candidate.path;
        user += '\n';
    }
    user += "\n最多返回 ";
    user += std::to_string(options.max_results);
    user += " 条。只输出 JSON 数组。";

    messages.push_back(AiMessage{.role = "system", .content = std::string(kSystemPrompt)});
    messages.push_back(AiMessage{.role = "user", .content = std::move(user)});
    return messages;
}

spot_status ParseSemanticReply(std::string_view text, const SemanticContext& context, std::size_t max_results,
                               std::vector<SemanticMatch>& out) {
    out.clear();
    const std::string_view array_text = ExtractJsonArray(text);
    if (array_text.empty()) {
        return SPOT_ERR_PARSE;
    }

    LlmJsonReader reader(array_text);
    yyjson_val* root = reader.root();
    if (!yyjson_is_arr(root)) {
        return SPOT_ERR_PARSE;
    }

    const std::size_t count = yyjson_arr_size(root);
    std::vector<bool> seen(context.candidates.size() + 1, false);
    for (std::size_t position = 0; position < count && out.size() < max_results; ++position) {
        yyjson_val* item = yyjson_arr_get(root, position);
        std::uint32_t label = 0;
        if (!ReadLabel(item, label) || label > context.candidates.size() || seen[label]) {
            continue;
        }
        seen[label] = true;

        SemanticMatch match;
        match.candidate = label - 1;
        if (yyjson_is_obj(item)) {
            for (const char* key : {"why", "reason"}) {
                yyjson_val* reason = yyjson_obj_get(item, key);
                if (reason != nullptr && yyjson_is_str(reason)) {
                    match.reason.assign(yyjson_get_str(reason), yyjson_get_len(reason));
                    break;
                }
            }
        }
        out.push_back(std::move(match));
    }

    return out.empty() ? SPOT_ERR_PARSE : SPOT_OK;
}

void MapSemanticMatches(const SemanticContext& context, const std::vector<SemanticMatch>& matches,
                        std::vector<SearchItem>& out) {
    out.clear();
    out.reserve(matches.size());
    std::uint32_t rank = 0;
    for (const SemanticMatch& match : matches) {
        if (match.candidate >= context.candidates.size()) {
            continue;
        }
        const SemanticCandidate& candidate = context.candidates[match.candidate];

        SearchItem item;
        item.id = candidate.id != 0 ? candidate.id : platform::StablePathId(candidate.path);
        item.kind = candidate.kind;
        item.source = SPOT_SOURCE_DEEP;
        item.match = SPOT_MATCH_NONE;
        /* 排名越靠前分数越高，保证模型顺序不被后续排序打乱。 */
        item.score = 1000u - rank * 10u;
        item.title = candidate.name;
        item.target = candidate.path;
        const auto slash = item.target.find_last_of("\\/");
        item.subtitle = slash == std::string::npos ? std::string{} : item.target.substr(0, slash);
        out.push_back(std::move(item));
        ++rank;
    }
}

SemanticSearchService::SemanticSearchService(AiService& ai, ContextProvider provider, SemanticOptions options)
    : ai_(ai), provider_(std::move(provider)), options_(options) {}

void SemanticSearchService::SetEnabled(bool enabled) noexcept {
    enabled_.store(enabled);
}

bool SemanticSearchService::enabled() const noexcept {
    return enabled_.load();
}

spot_status SemanticSearchService::Search(std::string_view query, std::size_t limit,
                                          const interop::CancelSource& cancel, std::vector<SearchItem>& out) {
    out.clear();
    if (!enabled_.load() || query.empty() || limit == 0 || !provider_ || !ai_.enabled()) {
        return SPOT_ERR_UNSUPPORTED;
    }
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }

    /* 未带触发前缀的普通查询不请求外部模型，直接返回空结果。 */
    if (!options_.trigger_prefix.empty()) {
        const std::string_view prefix = options_.trigger_prefix;
        if (query.starts_with(prefix)) {
            query.remove_prefix(prefix.size());
        } else if (prefix == "?" && query.starts_with(kFullWidthQuestionMark)) {
            query.remove_prefix(kFullWidthQuestionMark.size());
        } else {
            return SPOT_OK;
        }
        while (!query.empty()) {
            if (query.front() == ' ') {
                query.remove_prefix(1);
            } else if (query.starts_with(kFullWidthSpace)) {
                query.remove_prefix(kFullWidthSpace.size());
            } else {
                break;
            }
        }
        if (query.empty()) {
            return SPOT_OK;
        }
    }

    SemanticOptions options = options_;
    options.max_results = std::min(limit, options_.max_results);

    SemanticContext context;
    const spot_status collected = provider_(query, options.max_candidates, cancel, context);
    if (collected != SPOT_OK) {
        return collected;
    }
    if (context.candidates.empty()) {
        return SPOT_OK;
    }

    const std::vector<AiMessage> messages = BuildSemanticMessages(context, options);
    if (messages.empty()) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    AiChatRequest request;
    request.messages = messages;
    request.temperature = 0.0;
    request.timeout = options.timeout;

    const AiChatResult reply = ai_.Chat(request, cancel);
    if (reply.status != SPOT_OK) {
        return reply.status;
    }

    std::vector<SemanticMatch> matches;
    const spot_status parsed = ParseSemanticReply(reply.text, context, options.max_results, matches);
    if (parsed != SPOT_OK) {
        SPOT_LOG_WARN("semantic search reply had no usable candidates");
        return parsed;
    }

    MapSemanticMatches(context, matches, out);
    return SPOT_OK;
}

} // namespace spot::services
