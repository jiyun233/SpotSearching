#include "shell_common.h"

#include "app_services.h"

#include <chrono>
#include <cstdio>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "spot/common/log.h"
#include "spot/platform/logging.h"
#include "spot/platform/file_catalog.h"
#include "spot/platform/utf.h"
#include "spot/services/app_discovery.h"

namespace {

std::unique_ptr<SpotSearching::AppServices> g_services;

#ifdef _DEBUG
constexpr auto kLogLevel = SPOT_LOG_LEVEL_DEBUG;
#else
constexpr auto kLogLevel = SPOT_LOG_LEVEL_INFO;
#endif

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

/* Remove this target's pre-normalization cache key while refreshing old installs. */
std::uint64_t LegacyAppId(std::string_view target) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char ch : target) {
        hash = (hash ^ ch) * 1099511628211ull;
    }
    return hash == 0 ? 1 : hash;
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

    spot::platform::InitLogging(paths_->LogFile(), kLogLevel);
    SPOT_LOG_INFO("SpotSearching 启动");

    configuration_ = std::make_unique<spot::services::ConfigurationManager>(paths_->ConfigFile());
    const spot_status config_status = configuration_->Load();
    if (!spot_status_ok(config_status)) {
        SPOT_LOG_WARN("配置加载失败（%s），使用默认值", spot_status_name(config_status));
    }

    engine_ = std::make_unique<spot::interop::Engine>();
    cache_ = std::make_unique<spot::interop::QueryCache>(512);
    index_ = std::make_unique<spot::interop::SqliteIndex>();
    pool_ = std::make_shared<spot::interop::ThreadPool>(2, 64);
    index_alive_ = std::make_shared<std::atomic<bool>>(true);

    if (!engine_->valid() || !cache_->valid() || !pool_->valid()) {
        SPOT_LOG_CRITICAL("核心服务初始化失败");
    }

    const std::string database_utf8 = spot::platform::ToUtf8(paths_->DatabaseFile().native());
    const spot_status index_status = index_->open(database_utf8);
    if (!spot_status_ok(index_status)) {
        SPOT_LOG_WARN("索引数据库不可用（%s），本次只使用内存索引", spot_status_name(index_status));
        index_.reset();
    }

    coordinator_ = std::make_unique<spot::services::SearchCoordinator>(*engine_, *cache_, pool_);
    coordinator_->SetMaxResults(static_cast<std::size_t>(configuration_->config().max_results));
    coordinator_->SetIndexSource(index_.get());

    default_index_directories_ = spot::platform::AppPaths::DefaultIndexDirectories();
    if (configuration_->config().enable_file_index) {
        spot::services::FileIndexOptions options;
        options.directories = default_index_directories_;
        const auto& config = configuration_->config();
        for (std::size_t i = 0; i < config.index_dir_count; ++i) {
            options.directories.emplace_back(spot::platform::FromUtf8(config.index_dirs[i]));
        }
        options.cache_file = paths_->FileIndexFile();
        options.excluded_directories = {paths_->root};
        files_ = std::make_shared<spot::services::FileIndexService>(std::move(options));
        coordinator_->AddDeepSource(files_);
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        const auto pending = std::make_shared<std::atomic<bool>>(false);
        files_->SetChangedHandler([dispatcher, pending, alive = index_alive_, coordinator = coordinator_.get()] {
            if (pending->exchange(true)) {
                return;
            }
            try {
                if (!dispatcher.TryEnqueue([pending, alive, coordinator] {
                        pending->store(false);
                        if (alive->load(std::memory_order_acquire)) {
                            coordinator->Refresh();
                        }
                    })) {
                    pending->store(false);
                }
            } catch (...) {
                pending->store(false);
            }
        });
        files_->Start();
    }

    launcher_ = spot::ui::LauncherViewModel::Create(*coordinator_, strings_);

    SPOT_LOG_INFO("核心服务就绪，L1 索引条目数=%zu", engine_->size());
    StartAppIndexing();
}

AppServices::~AppServices() {
    /* 先让后台索引任务短路，再销毁线程池（析构会等待在途任务）。 */
    if (index_alive_) {
        index_alive_->store(false, std::memory_order_release);
    }
    if (coordinator_) {
        coordinator_->Shutdown();
    }
    if (files_) {
        files_->Stop();
    }
    launcher_.reset();
    coordinator_.reset();
    files_.reset();
    /* 线程池析构会等待在途任务结束：早于 L2 索引销毁，避免搜索任务用到已释放的索引。 */
    pool_.reset();
    index_.reset();
    cache_.reset();
    engine_.reset();
    index_storage_.clear();
    index_storage_.shrink_to_fit();
    index_alive_.reset();
    configuration_.reset();
    paths_.reset();
    spot::platform::ShutdownLogging();
}

struct AppServices::IndexTask {
    AppServices* owner = nullptr;
    std::shared_ptr<std::atomic<bool>> alive;
};

void AppServices::StartAppIndexing() {
    auto* task = new (std::nothrow) IndexTask{this, index_alive_};
    if (task == nullptr) {
        return;
    }
    const spot_status status = pool_->submit(&AppServices::RunIndexTask, task, nullptr);
    if (!spot_status_ok(status)) {
        delete task;
        SPOT_LOG_WARN("应用索引任务提交失败（%s）", spot_status_name(status));
    }
}

void AppServices::RunIndexTask(void* user, const spot_cancel_source* cancel) {
    std::unique_ptr<IndexTask> task(static_cast<IndexTask*>(user));
    if (cancel != nullptr && spot_cancel_source_is_cancelled(cancel)) {
        return;
    }
    if (!task->alive->load(std::memory_order_acquire)) {
        return;
    }
    task->owner->IndexInstalledApps();
}

void AppServices::IndexInstalledApps() {
    const auto started = std::chrono::steady_clock::now();
    const std::vector<spot::services::DiscoveredApp> apps = spot::services::DiscoverInstalledApps();

    /* 一次 reserve 后不再增长：字符串地址稳定，才能安全地借用给 L1 引擎。 */
    index_storage_.clear();
    index_storage_.reserve(apps.size() * 3);
    for (const spot::services::DiscoveredApp& app : apps) {
        index_storage_.push_back(app.title);
        index_storage_.push_back(app.target);
        index_storage_.push_back(app.keywords);
    }

    std::size_t indexed = 0;
    std::vector<spot_index_entry> persist;
    persist.reserve(apps.size());
    for (std::size_t i = 0; i < apps.size(); ++i) {
        const std::string& title = index_storage_[i * 3];
        const std::string& target = index_storage_[i * 3 + 1];
        const std::string& keywords = index_storage_[i * 3 + 2];
        const std::uint64_t id = spot::platform::StablePathId(target);
        const std::uint64_t legacy_id = LegacyAppId(target);
        if (index_ && legacy_id != id) {
            index_->remove(legacy_id);
        }

        spot_item item{};
        item.id = id;
        item.kind = SPOT_ITEM_APP;
        item.title = spot_str_from(title.data(), title.size());
        item.subtitle = spot_str_empty();
        item.target = spot_str_from(target.data(), target.size());
        item.keywords = spot_str_from(keywords.data(), keywords.size());

        if (spot_status_ok(engine_->add(item))) {
            ++indexed;
        }

        /* 同步落一份到 L2：重启后内存索引还没填满时也能立刻命中。 */
        spot_index_entry entry{};
        entry.id = id;
        entry.kind = SPOT_ITEM_APP;
        entry.title = item.title;
        entry.subtitle = spot_str_empty();
        entry.target = item.target;
        entry.keywords = item.keywords;
        persist.push_back(entry);
    }

    if (index_ && !persist.empty()) {
        const spot_status status = index_->upsert(persist.data(), persist.size());
        if (!spot_status_ok(status)) {
            SPOT_LOG_WARN("写入 L2 索引失败（%s）", spot_status_name(status));
        }
    }

    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    SPOT_LOG_INFO("应用发现完成：发现 %zu 个，入索引 %zu 个，L2 条目数 %zu，耗时 %lld ms", apps.size(), indexed,
                  index_ ? index_->count() : 0u, static_cast<long long>(elapsed.count()));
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

winrt::Windows::Foundation::IAsyncOperation<int32_t> AppServices::SaveSearchSettings(
    int max_results, std::optional<std::vector<std::string>> directories) {
    if (max_results < 1 || max_results > 200) {
        co_return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (settings_saving_) {
        co_return SPOT_ERR_CANCELLED;
    }

    auto candidate = std::make_unique<spot::services::ConfigurationManager>(configuration_->path());
    const auto& original = configuration_->config();
    auto& updated = candidate->config();
    updated = original;
    updated.index_dirs = nullptr;
    updated.index_dir_count = 0;
    updated.max_results = max_results;
    if (!directories) {
        for (std::size_t i = 0; i < original.index_dir_count; ++i) {
            const auto status = spot_config_add_index_dir(&updated, spot_str_from_cstr(original.index_dirs[i]));
            if (status != SPOT_OK) {
                co_return status;
            }
        }
    } else {
        for (const auto& directory : *directories) {
            const auto status = spot_config_add_index_dir(&updated, spot_str_from_cstr(directory.c_str()));
            if (status != SPOT_OK) {
                co_return status;
            }
        }
    }

    auto roots = default_index_directories_;
    if (directories) {
        for (const auto& directory : *directories) {
            roots.emplace_back(spot::platform::FromUtf8(directory));
        }
    }
    const winrt::apartment_context ui;
    const auto alive = index_alive_;
    settings_saving_ = true;
    co_await winrt::resume_background();
    spot_status status = SPOT_ERR_IO;
    try {
        status = candidate->Save();
    } catch (const std::exception& error) {
        SPOT_LOG_WARN("settings save failed: %s", error.what());
    }
    co_await ui;
    if (!alive->load(std::memory_order_acquire)) {
        co_return SPOT_ERR_CANCELLED;
    }
    settings_saving_ = false;
    if (status == SPOT_OK) {
        configuration_ = std::move(candidate);
        if (directories && files_) {
            /* L0 may remember a file opened under the previous scope. */
            cache_->clear();
            files_->SetDirectories(std::move(roots));
        }
        if (const auto limit = static_cast<std::size_t>(max_results); limit != coordinator_->max_results()) {
            coordinator_->SetMaxResults(limit);
            coordinator_->Refresh();
        }
    }
    co_return status;
}

bool AppServices::ApplyHotkey(std::wstring_view text) {
    if (settings_saving_) {
        return false;
    }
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

ThemeChoice AppServices::theme() const noexcept {
    return configuration_ ? ParseThemeKey(configuration_->config().theme) : ThemeChoice::System;
}

bool AppServices::ApplyTheme(ThemeChoice choice) {
    if (settings_saving_) {
        return false;
    }
    const std::string key{ThemeKeyOf(choice)};
    std::snprintf(configuration_->config().theme, sizeof(configuration_->config().theme), "%s", key.c_str());

    const spot_status status = configuration_->Save();
    if (!spot_status_ok(status)) {
        SPOT_LOG_WARN("保存主题配置失败（%s）", spot_status_name(status));
    }

    if (theme_changed_) {
        theme_changed_();
    }
    SPOT_LOG_INFO("主题切换为：%s", key.c_str());
    return spot_status_ok(status);
}

void AppServices::SetThemeChangedHandler(std::function<void()> handler) {
    theme_changed_ = std::move(handler);
}

} // namespace SpotSearching
