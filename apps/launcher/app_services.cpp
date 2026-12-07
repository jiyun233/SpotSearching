#include "shell_common.h"

#include "app_services.h"

#include <chrono>
#include <cstdio>
#include <string>

#include "spot/common/log.h"
#include "spot/platform/logging.h"
#include "spot/platform/utf.h"

namespace {

std::unique_ptr<SpotSearching::AppServices> g_services;

/* 用 .resw + ResourceLoader 注入文案；取不到资源时回退为 key。 */
spot::ui::Strings BuildStrings() {
    using winrt::Windows::ApplicationModel::Resources::ResourceLoader;

    ResourceLoader loader{nullptr};
    try {
        loader = ResourceLoader::GetForViewIndependentUse(L"Resources");
    } catch (...) {
        return spot::ui::Strings{};
    }

    return spot::ui::Strings{[loader](std::wstring_view key) -> std::wstring {
        /* PRI 里 resw 的 "A.B" 键会展开成 A/B 子路径，这里做同样的映射。 */
        std::wstring path{key};
        std::replace(path.begin(), path.end(), L'.', L'/');
        try {
            const winrt::hstring value = loader.GetString(winrt::hstring{path});
            return std::wstring{value.c_str(), value.size()};
        } catch (...) {
            return {};
        }
    }};
}

std::uint64_t NowUnixSeconds() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(duration_cast<seconds>(system_clock::now().time_since_epoch()).count());
}

} // namespace

namespace SpotSearching {

AppServices& AppServices::Instance() {
    if (!g_services) {
        g_services = std::unique_ptr<AppServices>(new AppServices());
    }
    return *g_services;
}

void AppServices::Teardown() {
    g_services.reset();
}

AppServices::AppServices() : strings_(BuildStrings()) {
    paths_ = std::make_unique<spot::platform::AppPaths>(spot::platform::AppPaths::Resolve());
    if (!paths_->EnsureDirectories()) {
        SPOT_LOG_WARN("部分应用目录创建失败，日志或缓存可能不可用");
    }

    spot::platform::InitLogging(paths_->LogFile(), SPOT_LOG_LEVEL_INFO);
    SPOT_LOG_INFO("SpotSearching 启动");

    configuration_ = std::make_unique<spot::services::ConfigurationManager>(paths_->ConfigFile());
    const spot_status config_status = configuration_->Load();
    if (!spot_status_ok(config_status)) {
        SPOT_LOG_WARN("配置加载失败（%s），使用默认值", spot_status_name(config_status));
    }

    engine_ = std::make_unique<spot::interop::Engine>();
    cache_ = std::make_unique<spot::interop::QueryCache>(512);
    pool_ = std::make_shared<spot::interop::ThreadPool>(2, 64);

    if (!engine_->valid() || !cache_->valid() || !pool_->valid()) {
        SPOT_LOG_CRITICAL("核心服务初始化失败");
    }

    coordinator_ = std::make_unique<spot::services::SearchCoordinator>(*engine_, *cache_, pool_);
    coordinator_->SetMaxResults(static_cast<std::size_t>(configuration_->config().max_results));

    launcher_ = spot::ui::LauncherViewModel::Create(*coordinator_, strings_);

    /* P3：应用/文件发现尚未接入，此处 L1 索引为空。 */
    SPOT_LOG_INFO("核心服务就绪，L1 索引条目数=%zu", engine_->size());
}

AppServices::~AppServices() {
    if (coordinator_) {
        coordinator_->Shutdown();
    }
    launcher_.reset();
    coordinator_.reset();
    pool_.reset();
    cache_.reset();
    engine_.reset();
    configuration_.reset();
    paths_.reset();
    spot::platform::ShutdownLogging();
}

void AppServices::RecordInvocation(std::wstring_view query, const spot::ui::LauncherItem& item) {
    if (!cache_ || item.id == 0 || query.empty()) {
        return;
    }

    const std::string query_utf8 = spot::platform::ToUtf8(query);
    const std::string title_utf8 = spot::platform::ToUtf8(item.title);
    const std::string subtitle_utf8 = spot::platform::ToUtf8(item.subtitle);
    const std::string target_utf8 = spot::platform::ToUtf8(item.target);

    spot_cache_hit hit{};
    hit.id = item.id;
    hit.kind = item.kind;
    hit.title = spot_str_from(title_utf8.data(), title_utf8.size());
    hit.subtitle = spot_str_from(subtitle_utf8.data(), subtitle_utf8.size());
    hit.target = spot_str_from(target_utf8.data(), target_utf8.size());
    hit.use_count = 0;
    hit.last_used_unix = NowUnixSeconds();

    const spot_status status = cache_->record(query_utf8, hit, NowUnixSeconds());
    if (!spot_status_ok(status)) {
        SPOT_LOG_WARN("写入查询缓存失败（%s）", spot_status_name(status));
    }
}

bool AppServices::ApplyHotkey(std::wstring_view text) {
    const spot::platform::HotkeySpec spec = spot::platform::ParseHotkey(text);
    if (!spec.valid()) {
        return false;
    }

    const std::string hotkey_utf8 = spot::platform::ToUtf8(spot::platform::FormatHotkey(spec));
    if (!shell_events_.UpdateHotkey(spec)) {
        /* 注册失败（被占用或服务未启动）：不落盘，保持原快捷键有效。 */
        SPOT_LOG_WARN("全局快捷键注册失败：%s", hotkey_utf8.c_str());
        return false;
    }

    std::snprintf(configuration_->config().hotkey, sizeof(configuration_->config().hotkey), "%s", hotkey_utf8.c_str());
    const spot_status status = configuration_->Save();
    if (!spot_status_ok(status)) {
        SPOT_LOG_WARN("保存快捷键配置失败（%s）", spot_status_name(status));
    }
    SPOT_LOG_INFO("全局快捷键更新为：%s", hotkey_utf8.c_str());
    return true;
}

} // namespace SpotSearching
