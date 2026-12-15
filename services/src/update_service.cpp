#include "spot/services/update_service.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "spot/common/log.h"
#include "spot/platform/child_process.h"
#include "spot/platform/crypto.h"
#include "spot/platform/utf.h"
#include "spot/services/llm_json.h"

namespace spot::services {
namespace {

constexpr std::size_t kSha256HexLength = 64;

std::string_view Trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
    }
    return text;
}

bool IsLoopbackUrl(std::string_view url) {
    return url.starts_with("http://127.0.0.1") || url.starts_with("http://localhost") ||
           url.starts_with("http://[::1]");
}

bool IsSecureUrl(std::string_view url) {
    return url.starts_with("https://") || IsLoopbackUrl(url);
}

bool HasScheme(std::string_view url) {
    return url.find("://") != std::string_view::npos;
}

/* 清单里的安装包地址允许相对路径；以清单 URL 为基准补全。 */
std::string ResolveUrl(std::string_view base, std::string_view relative) {
    if (relative.empty() || IsSecureUrl(relative)) {
        return std::string{relative};
    }
    if (HasScheme(relative)) {
        return {};
    }
    const std::size_t scheme = base.find("://");
    if (scheme == std::string_view::npos) {
        return {};
    }
    const std::size_t authority_end = base.find('/', scheme + 3);
    const std::string_view prefix =
        base.substr(0, authority_end == std::string_view::npos ? base.size() : authority_end);
    if (relative.starts_with("//")) {
        return std::string{base.substr(0, scheme + 1)} + std::string{relative};
    }
    if (relative.starts_with("/")) {
        return std::string{prefix} + std::string{relative};
    }
    const std::size_t slash = base.rfind('/');
    if (slash == std::string_view::npos || slash < scheme + 3) {
        return std::string{prefix} + "/" + std::string{relative};
    }
    return std::string{base.substr(0, slash + 1)} + std::string{relative};
}

bool IsHexDigest(std::string_view text) {
    if (text.size() != kSha256HexLength) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    });
}

std::string LowerAscii(std::string_view text) {
    std::string out{text};
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return out;
}

std::string SanitizeVersion(std::string_view version) {
    std::string out;
    out.reserve(version.size());
    for (const char ch : version) {
        const bool safe = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                          ch == '.' || ch == '-' || ch == '_';
        if (safe) {
            out.push_back(ch);
        }
    }
    return out;
}

std::string JsonString(yyjson_val* object, const char* key) {
    yyjson_val* value = yyjson_obj_get(object, key);
    if (value == nullptr || !yyjson_is_str(value)) {
        return {};
    }
    return {yyjson_get_str(value), yyjson_get_len(value)};
}

bool JsonBool(yyjson_val* object, const char* key, bool fallback) {
    yyjson_val* value = yyjson_obj_get(object, key);
    return value != nullptr && yyjson_is_bool(value) ? yyjson_get_bool(value) : fallback;
}

void SetError(std::string* error, std::string_view text) {
    if (error != nullptr) {
        *error = text;
    }
}

} // namespace

UpdateService::UpdateService(std::shared_ptr<spot::platform::HttpClient> http, std::filesystem::path update_dir,
                             std::string current_version)
    : http_(std::move(http)), update_dir_(std::move(update_dir)), current_version_(std::move(current_version)) {}

bool UpdateService::ParseVersion(std::string_view text, std::vector<int>* parts, std::string* prerelease) {
    text = Trim(text);
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) {
        text.remove_prefix(1);
    }
    if (text.empty()) {
        return false;
    }

    const std::size_t plus = text.find('+');
    if (plus != std::string_view::npos) {
        text = text.substr(0, plus);
    }
    const std::size_t dash = text.find('-');
    const std::string_view core = dash == std::string_view::npos ? text : text.substr(0, dash);
    if (prerelease != nullptr) {
        prerelease->assign(dash == std::string_view::npos ? std::string_view{} : text.substr(dash + 1));
    }
    if (core.empty()) {
        return false;
    }

    std::vector<int> parsed;
    std::size_t start = 0;
    while (start <= core.size()) {
        const std::size_t dot = core.find('.', start);
        const std::string_view token =
            core.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
        if (token.empty() || token.size() > 9) {
            return false;
        }
        int value = 0;
        for (const char ch : token) {
            if (ch < '0' || ch > '9') {
                return false;
            }
            value = value * 10 + (ch - '0');
        }
        parsed.push_back(value);
        if (dot == std::string_view::npos) {
            break;
        }
        start = dot + 1;
    }
    if (parsed.empty()) {
        return false;
    }
    if (parts != nullptr) {
        *parts = std::move(parsed);
    }
    return true;
}

int UpdateService::CompareVersions(std::string_view left, std::string_view right) {
    std::vector<int> left_parts;
    std::vector<int> right_parts;
    std::string left_pre;
    std::string right_pre;
    if (!ParseVersion(left, &left_parts, &left_pre) || !ParseVersion(right, &right_parts, &right_pre)) {
        return 0;
    }
    const std::size_t count = std::max(left_parts.size(), right_parts.size());
    for (std::size_t i = 0; i < count; ++i) {
        const int a = i < left_parts.size() ? left_parts[i] : 0;
        const int b = i < right_parts.size() ? right_parts[i] : 0;
        if (a != b) {
            return a < b ? -1 : 1;
        }
    }
    /* 预发布版本低于同号正式版；都带后缀时按字典序比较。 */
    if (left_pre.empty() != right_pre.empty()) {
        return left_pre.empty() ? 1 : -1;
    }
    if (left_pre != right_pre) {
        return left_pre < right_pre ? -1 : 1;
    }
    return 0;
}

bool UpdateService::ParseManifest(std::string_view json, UpdateRelease* release, std::string* error) {
    if (release == nullptr) {
        SetError(error, "release is null");
        return false;
    }
    LlmJsonReader reader{json};
    yyjson_val* root = reader.root();
    if (root == nullptr || !yyjson_is_obj(root)) {
        SetError(error, "清单不是 JSON 对象");
        return false;
    }

    UpdateRelease parsed;
    parsed.version = JsonString(root, "version");
    parsed.channel = JsonString(root, "channel");
    parsed.installer_url = JsonString(root, "installerUrl");
    parsed.sha256 = LowerAscii(JsonString(root, "sha256"));
    parsed.notes_url = JsonString(root, "notesUrl");
    parsed.min_version = JsonString(root, "minVersion");
    parsed.signature_required = JsonBool(root, "signatureRequired", false);

    if (!ParseVersion(parsed.version, nullptr)) {
        SetError(error, "清单版本号无效");
        return false;
    }
    if (parsed.channel.empty()) {
        parsed.channel = "stable";
    }
    if (parsed.installer_url.empty()) {
        SetError(error, "清单缺少安装包地址");
        return false;
    }
    if (HasScheme(parsed.installer_url) && !IsSecureUrl(parsed.installer_url)) {
        SetError(error, "安装包地址必须是 HTTPS");
        return false;
    }
    if (!IsHexDigest(parsed.sha256)) {
        SetError(error, "清单缺少合法的 SHA-256");
        return false;
    }
    *release = std::move(parsed);
    return true;
}

UpdateCheckResult UpdateService::CheckForUpdate(std::string_view manifest_url, std::string_view channel,
                                                const spot::interop::CancelSource* cancel) const {
    UpdateCheckResult result;
    const std::string_view url = Trim(manifest_url);
    if (url.empty()) {
        result.status = SPOT_ERR_INVALID_ARGUMENT;
        result.error = "未配置更新清单地址";
        return result;
    }
    if (!IsSecureUrl(url)) {
        result.status = SPOT_ERR_INVALID_ARGUMENT;
        result.error = "更新清单地址必须是 HTTPS";
        return result;
    }
    if (!http_) {
        result.status = SPOT_ERR_INTERNAL;
        result.error = "HTTP 客户端不可用";
        return result;
    }

    spot::platform::HttpRequest request;
    request.url = std::string{url};
    request.timeout = std::chrono::seconds{15};
    request.headers.emplace_back("Accept", "application/json");
    const spot::platform::HttpResponse response = http_->Send(request, cancel);
    if (response.status != SPOT_OK) {
        result.status = response.status;
        result.error = "更新清单请求失败";
        return result;
    }
    if (response.http_status == 404) {
        result.status = SPOT_ERR_NOT_FOUND;
        result.error = "更新清单不存在";
        return result;
    }
    if (response.http_status != 200) {
        result.status = SPOT_ERR_IO;
        result.error = "更新清单返回 HTTP " + std::to_string(response.http_status);
        return result;
    }

    result.status = ParseManifest(response.body, &result.release, &result.error) ? SPOT_OK : SPOT_ERR_PARSE;
    if (result.status != SPOT_OK) {
        return result;
    }
    if (!IsSecureUrl(result.release.installer_url)) {
        result.release.installer_url = ResolveUrl(url, result.release.installer_url);
        if (!IsSecureUrl(result.release.installer_url)) {
            result.status = SPOT_ERR_PARSE;
            result.error = "安装包地址不是有效的 HTTPS 地址";
            return result;
        }
    }
    if (!channel.empty() && result.release.channel != channel) {
        SPOT_LOG_INFO("更新清单通道不匹配（期望 %.*s，实际 %s）", static_cast<int>(channel.size()), channel.data(),
                      result.release.channel.c_str());
        result.available = false;
        return result;
    }
    result.available = CompareVersions(result.release.version, current_version_) > 0;
    return result;
}

UpdateDownloadResult UpdateService::Download(const UpdateRelease& release, const spot::interop::CancelSource* cancel) {
    UpdateDownloadResult result;
    if (!IsSecureUrl(release.installer_url) || !IsHexDigest(release.sha256) || release.version.empty()) {
        result.status = SPOT_ERR_INVALID_ARGUMENT;
        result.error = "发布信息不完整";
        return result;
    }
    if (!http_) {
        result.status = SPOT_ERR_INTERNAL;
        result.error = "HTTP 客户端不可用";
        return result;
    }

    const std::string version = SanitizeVersion(release.version);
    const std::filesystem::path cache = update_dir_ / L"cache";
    std::error_code error;
    std::filesystem::create_directories(cache, error);
    if (error) {
        result.status = SPOT_ERR_IO;
        result.error = "无法创建更新缓存目录";
        return result;
    }
    const std::filesystem::path target = cache / ("SpotSearching-Setup-" + version + ".exe");
    const std::filesystem::path partial = target.native() + L".part";

    if (std::filesystem::exists(target, error)) {
        const auto digest = spot::platform::Sha256File(target);
        if (digest && LowerAscii(*digest) == release.sha256) {
            result.status = SPOT_OK;
            result.path = target;
            return result;
        }
        std::filesystem::remove(target, error);
    }

    spot::platform::HttpRequest request;
    request.url = release.installer_url;
    request.timeout = std::chrono::minutes{10};
    request.download_path = partial;
    const spot::platform::HttpResponse response = http_->Send(request, cancel);
    if (response.status != SPOT_OK) {
        std::filesystem::remove(partial, error);
        result.status = response.status;
        result.error = "安装包下载失败";
        return result;
    }
    if (response.http_status != 200) {
        std::filesystem::remove(partial, error);
        result.status = SPOT_ERR_IO;
        result.error = "安装包下载返回 HTTP " + std::to_string(response.http_status);
        return result;
    }

    std::string hash_error;
    const auto digest = spot::platform::Sha256File(partial, &hash_error);
    if (!digest || LowerAscii(*digest) != release.sha256) {
        std::filesystem::remove(partial, error);
        result.status = SPOT_ERR_PARSE;
        result.error = digest ? "安装包 SHA-256 不匹配" : "无法计算安装包 SHA-256：" + hash_error;
        return result;
    }
    if (release.signature_required && !spot::platform::VerifyAuthenticode(partial, &hash_error)) {
        std::filesystem::remove(partial, error);
        result.status = SPOT_ERR_PARSE;
        result.error = "安装包签名无效：" + hash_error;
        return result;
    }

    std::filesystem::remove(target, error);
    std::filesystem::rename(partial, target, error);
    if (error) {
        std::filesystem::remove(partial, error);
        result.status = SPOT_ERR_IO;
        result.error = "无法写入更新缓存";
        return result;
    }
    result.status = SPOT_OK;
    result.path = target;
    return result;
}

bool UpdateService::LaunchInstaller(const std::filesystem::path& installer, std::string* error) const {
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(installer, file_error)) {
        SetError(error, "安装包不存在");
        return false;
    }
    const std::string log_path = spot::platform::ToUtf8((update_dir_ / L"install.log").native());
    return spot::platform::StartDetachedProcess(
        installer,
        {"/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/NOCANCEL", "/CLOSEAPPLICATIONS", "/LOG=" + log_path},
        error);
}

std::vector<CachedInstaller> UpdateService::CachedInstallers() const {
    std::vector<CachedInstaller> installers;
    std::error_code error;
    const std::filesystem::path cache = update_dir_ / L"cache";
    for (const auto& entry : std::filesystem::directory_iterator(cache, error)) {
        if (error) {
            break;
        }
        const std::string filename = spot::platform::ToUtf8(entry.path().filename().native());
        constexpr std::string_view prefix = "SpotSearching-Setup-";
        if (!entry.is_regular_file(error) || !filename.starts_with(prefix) || entry.path().extension() != L".exe") {
            continue;
        }
        const std::string version =
            filename.substr(prefix.size(), filename.size() - prefix.size() - std::string_view{".exe"}.size());
        if (!ParseVersion(version, nullptr) || CompareVersions(version, current_version_) >= 0) {
            continue;
        }
        installers.push_back({version, entry.path()});
    }
    std::sort(installers.begin(), installers.end(), [](const CachedInstaller& left, const CachedInstaller& right) {
        return CompareVersions(left.version, right.version) > 0;
    });
    return installers;
}

} // namespace spot::services
