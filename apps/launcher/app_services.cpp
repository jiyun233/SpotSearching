#include "shell_common.h"

#include "app_services.h"

#include <chrono>
#include <mutex>
#include <winrt/Microsoft.Windows.ApplicationModel.Resources.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "spot/common/log.h"
#include "spot/common/version.h"
#include "spot/platform/logging.h"
#include "spot/platform/file_catalog.h"
#include "spot/platform/utf.h"
#include "spot/services/app_discovery.h"
#include "spot/services/llm_provider.h"
#include "spot/services/llm_provider_catalog.h"

namespace {

std::unique_ptr<SpotSearching::AppServices> g_services;

#ifdef _DEBUG
constexpr auto kLogLevel = SPOT_LOG_LEVEL_DEBUG;
#else
constexpr auto kLogLevel = SPOT_LOG_LEVEL_INFO;
#endif

constexpr std::array kLanguageKeys{"system", "en-US", "zh-CN"};

SpotSearching::LanguageChoice ParseLanguage(std::string_view key) {
    if (key == kLanguageKeys[1]) {
        return SpotSearching::LanguageChoice::English;
    }
    if (key == kLanguageKeys[2]) {
        return SpotSearching::LanguageChoice::Chinese;
    }
    return SpotSearching::LanguageChoice::System;
}

spot::ui::Strings BuildStrings(std::shared_ptr<std::atomic<SpotSearching::LanguageChoice>> language) {
    using namespace winrt::Microsoft::Windows::ApplicationModel::Resources;
    try {
        ResourceManager manager;
        auto map = manager.MainResourceMap().GetSubtree(L"Resources");
        std::array contexts{manager.CreateResourceContext(), manager.CreateResourceContext(),
                            manager.CreateResourceContext()};
        contexts[1].QualifierValues().Insert(L"Language", L"en-US");
        contexts[2].QualifierValues().Insert(L"Language", L"zh-CN");
        auto mutex = std::make_shared<std::mutex>();
        return spot::ui::Strings{[map, contexts, language = std::move(language), mutex](std::wstring_view key) {
            if (key.empty()) {
                return std::wstring{};
            }
            std::wstring path{key};
            std::replace(path.begin(), path.end(), L'.', L'/');
            try {
                const std::lock_guard lock(*mutex);
                const auto index = static_cast<std::size_t>(language->load(std::memory_order_relaxed));
                auto value = map.TryGetValue(winrt::hstring{path}, contexts[index]);
                if (!value && index != 1) {
                    value = map.TryGetValue(winrt::hstring{path}, contexts[1]);
                }
                return value ? std::wstring{value.ValueAsString()} : std::wstring{};
            } catch (const winrt::hresult_error&) {
                return std::wstring{};
            }
        }};
    } catch (const winrt::hresult_error&) {
        return {};
    }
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

AppServices::AppServices()
    : language_(std::make_shared<std::atomic<LanguageChoice>>(LanguageChoice::System)),
      strings_(BuildStrings(language_)) {
    service_alive_ = std::make_shared<std::atomic<bool>>(true);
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

    language_->store(ParseLanguage(configuration_->config().language), std::memory_order_relaxed);
    spot::platform::SetLogLevel(configuration_->config().log_level);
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

    history_ = std::make_unique<spot::interop::History>();
    const spot_status history_status = history_->open(spot::platform::ToUtf8(paths_->HistoryFile().native()));
    if (!spot_status_ok(history_status)) {
        SPOT_LOG_WARN("历史数据库不可用（%s），本次不记录查询与启动历史", spot_status_name(history_status));
        history_.reset();
    }

    /* L0 缓存从磁盘恢复；文件缺失是首次运行的正常情况，损坏时保持空缓存。 */
    const auto cache_file = paths_->QueryCacheFile();
    if (std::filesystem::exists(cache_file)) {
        const spot_status cache_status = cache_->load(spot::platform::ToUtf8(cache_file.native()), NowUnixSeconds());
        if (!spot_status_ok(cache_status)) {
            SPOT_LOG_WARN("查询缓存恢复失败（%s），使用空缓存", spot_status_name(cache_status));
        }
    }

    coordinator_ = std::make_unique<spot::services::SearchCoordinator>(*engine_, *cache_, pool_);
    coordinator_->SetMaxResults(static_cast<std::size_t>(configuration_->config().max_results));
    coordinator_->SetIndexSource(index_.get());
    const auto& search_config = configuration_->config();
    coordinator_->SetPreferences(
        {search_config.search_apps != 0, search_config.search_files != 0, search_config.sort_by_name != 0});

    ApplyWindowsSearchSource(search_config.enable_windows_search != 0 && search_config.search_files != 0);

    default_index_directories_ = spot::platform::AppPaths::DefaultIndexDirectories();
    if (configuration_->config().enable_file_index) {
        StartFileIndexing();
    }

    launcher_ = spot::ui::LauncherViewModel::Create(*coordinator_, strings_);

    http_ = spot::platform::MakeWinHttpClient();
    credentials_ = spot::platform::MakeWindowsCredentialStore();
    updates_ = std::make_shared<spot::services::UpdateService>(http_, paths_->update_dir, SPOT_VERSION_STRING);
    ai_ = std::make_unique<spot::services::AiService>();
    content_sync_worker_ = std::jthread([this](std::stop_token stop) { ContentSyncLoop(stop); });
    ApplyAiConfiguration();
    InitializePlugins();

    SPOT_LOG_INFO("核心服务就绪，L1 索引条目数=%zu", engine_->size());
    StartAppIndexing();
}

AppServices::~AppServices() {
    /* 先标记服务不可用：后台协程切回 UI 线程后会据此提前返回。 */
    if (service_alive_) {
        service_alive_->store(false, std::memory_order_release);
    }
    /* 先让后台索引任务短路，再销毁线程池（析构会等待在途任务）。 */
    if (index_alive_) {
        index_alive_->store(false, std::memory_order_release);
    }
    if (content_sync_worker_.joinable()) {
        content_sync_worker_.request_stop();
    }
    {
        std::lock_guard lock(content_sync_mutex_);
        content_sync_requested_ = false;
        if (content_sync_cancel_) {
            content_sync_cancel_->cancel();
        }
    }
    content_sync_cv_.notify_all();
    if (content_sync_worker_.joinable()) {
        content_sync_worker_.join();
    }
    /* 语义/向量搜索持有 AiService 引用：必须在 AiService 与索引服务之前释放。 */
    if (coordinator_) {
        coordinator_->RemoveDeepSource("llm_semantic");
        coordinator_->RemoveDeepSource("embedding_search");
        coordinator_->RemoveDeepSource("web_search");
        coordinator_->RemoveDeepSource("plugins");
    }
    semantic_.reset();
    embedding_.reset();
    web_search_.reset();
    plugin_source_.reset();
    content_sync_cancel_.reset();
    ai_.reset();
    if (app_index_worker_.joinable()) {
        app_index_worker_.request_stop();
        app_index_worker_.join();
    }
    if (coordinator_) {
        coordinator_->Shutdown();
    }
    if (files_) {
        files_->Stop();
    }
    launcher_.reset();
    coordinator_.reset();
    plugin_host_.reset();
    files_.reset();
    updates_.reset();
    http_.reset();
    credentials_.reset();
    /* 线程池析构会等待在途任务结束：早于 L2 索引销毁，避免搜索任务用到已释放的索引。 */
    pool_.reset();
    PersistQueryCache();
    index_.reset();
    history_.reset();
    windows_search_.reset();
    cache_.reset();
    engine_.reset();
    index_alive_.reset();
    configuration_.reset();
    paths_.reset();
    spot::platform::ShutdownLogging();
}

void AppServices::PersistQueryCache() {
    if (!cache_ || !paths_) {
        return;
    }
    const spot_status status = cache_->save(spot::platform::ToUtf8(paths_->QueryCacheFile().native()));
    if (!spot_status_ok(status)) {
        SPOT_LOG_WARN("查询缓存持久化失败（%s）", spot_status_name(status));
    }
}

void AppServices::ApplyWindowsSearchSource(bool enabled) {
    if (!coordinator_) {
        return;
    }
    /* 幂等：先移除再按需加入，避免热生效时重复注册同一来源。 */
    coordinator_->RemoveDeepSource("windows_search");
    if (enabled) {
        if (!windows_search_) {
            windows_search_ = std::make_shared<spot::services::WindowsSearchSource>();
        }
        coordinator_->AddDeepSource(windows_search_);
    }
}

void AppServices::ApplyAiConfiguration() {
    if (!coordinator_ || !configuration_ || !ai_) {
        return;
    }
    /* 先停掉在途内容索引同步并等待其退出，避免旧 Provider 被释放后仍被引用。 */
    {
        std::unique_lock lock(content_sync_mutex_);
        content_sync_requested_ = false;
        if (content_sync_cancel_) {
            content_sync_cancel_->cancel();
        }
        content_sync_cv_.wait(lock, [this] { return !content_sync_busy_; });
    }
    coordinator_->RemoveDeepSource("llm_semantic");
    coordinator_->RemoveDeepSource("embedding_search");
    coordinator_->RemoveDeepSource("web_search");
    semantic_.reset();
    embedding_.reset();
    web_search_.reset();

    const auto& config = configuration_->config();
    /* 每次都重建注册表：配置变更后旧 Provider 必须失效。 */
    ai_ = std::make_unique<spot::services::AiService>();

    const spot_llm_provider* active =
        spot_config_find_llm_provider_const(&config, spot_str_from_cstr(config.ai_active_provider));
    bool ready = false;
    bool provider_can_embed = false;
    if (active != nullptr && http_ != nullptr) {
        spot::services::LlmProviderOptions options;
        if (spot::services::MakeLlmProviderOptions(*active, options)) {
            provider_can_embed =
                options.format == spot::services::LlmFormat::OpenAi &&
                (options.capabilities & spot::services::ToMask(spot::services::AiCapability::Embedding)) != 0;
            ai_->Register(
                std::make_unique<spot::services::ConfigurableLlmProvider>(std::move(options), http_, credentials_));
            ready = true;
        } else {
            SPOT_LOG_WARN("LLM 提供商配置无效：%s", active->id);
        }
    }

    spot::services::SemanticOptions semantic_options;
    semantic_options.max_candidates = static_cast<std::size_t>(config.ai_context_candidates);
    semantic_options.max_results = static_cast<std::size_t>(config.max_results);
    semantic_options.include_apps = config.ai_context_apps != 0;

    const bool include_apps = config.ai_context_apps != 0;
    semantic_ = std::make_shared<spot::services::SemanticSearchService>(
        *ai_,
        [this, include_apps](std::string_view query, std::size_t max_candidates,
                             const spot::interop::CancelSource& cancel, spot::services::SemanticContext& out) {
            std::vector<spot::services::FileCandidate> files;
            if (files_) {
                const spot_status status = files_->CollectCandidates(query, max_candidates, cancel, files);
                if (status != SPOT_OK) {
                    return status;
                }
            }
            std::vector<spot::services::DiscoveredApp> apps;
            {
                const std::lock_guard lock(app_catalog_mutex_);
                if (app_catalog_) {
                    apps = *app_catalog_;
                }
            }
            out = spot::services::BuildSemanticContext(query, files, apps, include_apps);
            return SPOT_OK;
        },
        semantic_options);

    const bool enabled = ready && config.ai_semantic_enabled != 0 && config.ai_upload_consent != 0;
    semantic_->SetEnabled(enabled);
    if (enabled) {
        coordinator_->AddDeepSource(semantic_);
        SPOT_LOG_INFO("大模型语义搜索已启用：%s", config.ai_active_provider);
    }

    const bool vector_enabled =
        ready && provider_can_embed && config.ai_embeddings_enabled != 0 && config.ai_content_dir_count != 0;
    if (vector_enabled) {
        spot::services::EmbeddingSearchOptions embedding_options;
        embedding_options.model =
            config.ai_embedding_model[0] != '\0' ? config.ai_embedding_model : "text-embedding-3-small";
        embedding_options.max_results = static_cast<std::size_t>(config.max_results);
        for (std::size_t i = 0; i < config.ai_content_dir_count; ++i) {
            embedding_options.authorized_directories.emplace_back(config.ai_content_dirs[i]);
        }
        embedding_ = std::make_shared<spot::services::EmbeddingSearchService>(*ai_, paths_->VectorIndexFile(),
                                                                              std::move(embedding_options));
        const spot_status load_status = embedding_->Load();
        if (load_status != SPOT_OK) {
            SPOT_LOG_WARN("向量索引加载失败（%s），使用空索引", spot_status_name(load_status));
        }
        embedding_->SetEnabled(true);
        coordinator_->AddDeepSource(embedding_);
        SPOT_LOG_INFO("文件内容向量搜索已启用：模型=%s，授权目录=%zu", config.ai_embedding_model,
                      config.ai_content_dir_count);
        RequestContentSync();
    }

    if (config.ai_web_search_enabled != 0 && http_ != nullptr) {
        auto provider = std::make_shared<spot::services::BingRssWebSearchProvider>(http_);
        spot::services::WebSearchOptions web_options;
        web_options.max_results = 5;
        web_options.timeout = std::chrono::milliseconds{6000};
        web_search_ = std::make_shared<spot::services::WebSearchService>(std::move(provider), ai_.get(), web_options);
        web_search_->SetSummaryEnabled(config.ai_web_search_summary != 0);
        web_search_->SetEnabled(true);
        coordinator_->AddDeepSource(web_search_);
        SPOT_LOG_INFO("网络搜索已启用：Bing RSS（摘要=%d）", config.ai_web_search_summary != 0);
    }
}

void AppServices::RequestContentSync() {
    {
        std::lock_guard lock(content_sync_mutex_);
        content_sync_requested_ = true;
    }
    content_sync_cv_.notify_one();
}

void AppServices::ContentSyncLoop(std::stop_token stop) {
    for (;;) {
        std::shared_ptr<spot::services::EmbeddingSearchService> embedding;
        std::shared_ptr<spot::services::FileIndexService> files;
        std::shared_ptr<spot::interop::CancelSource> cancel;
        {
            std::unique_lock lock(content_sync_mutex_);
            content_sync_cv_.wait(lock, [&] { return stop.stop_requested() || content_sync_requested_; });
            if (stop.stop_requested()) {
                return;
            }
            content_sync_requested_ = false;
            if (content_sync_cancel_) {
                content_sync_cancel_->cancel();
            }
            cancel = std::make_shared<spot::interop::CancelSource>();
            content_sync_cancel_ = cancel;
            embedding = embedding_;
            files = files_;
            content_sync_busy_ = true;
        }

        spot_status status = SPOT_OK;
        if (embedding && files && embedding->enabled()) {
            const auto snapshot = files->Snapshot();
            if (snapshot && !snapshot->shards().empty()) {
                std::vector<spot::services::ContentFile> candidates;
                for (const auto& shard : snapshot->shards()) {
                    if (!shard.index || cancel->cancelled()) {
                        continue;
                    }
                    for (std::size_t i = 0; i < shard.index->size(); ++i) {
                        if (cancel->cancelled()) {
                            break;
                        }
                        const auto ordinal = static_cast<std::uint32_t>(i);
                        spot_file_entry entry{};
                        if (shard.index->entry(ordinal, entry) != SPOT_OK || entry.kind != SPOT_ITEM_FILE) {
                            continue;
                        }
                        std::size_t required = 0;
                        if (shard.index->path(ordinal, {}, required) != SPOT_OK || required == 0) {
                            continue;
                        }
                        std::string path(required, '\0');
                        if (shard.index->path(ordinal, path, required) != SPOT_OK) {
                            continue;
                        }
                        if (!path.empty() && path.back() == '\0') {
                            path.pop_back();
                        }
                        candidates.push_back(spot::services::ContentFile{.id = entry.id, .path = std::move(path)});
                    }
                }
                if (!cancel->cancelled()) {
                    status = embedding->Sync(candidates, *cancel);
                }
            }
        }
        if (status != SPOT_OK && status != SPOT_ERR_CANCELLED && status != SPOT_ERR_UNSUPPORTED) {
            SPOT_LOG_WARN("向量索引同步失败（%s）", spot_status_name(status));
        }
        {
            std::lock_guard lock(content_sync_mutex_);
            content_sync_busy_ = false;
        }
        content_sync_cv_.notify_all();
    }
}

void AppServices::StartFileIndexing() {
    spot::services::FileIndexOptions options;
    options.directories = default_index_directories_;
    const auto& config = configuration_->config();
    for (std::size_t i = 0; i < config.index_dir_count; ++i) {
        options.directories.emplace_back(spot::platform::FromUtf8(config.index_dirs[i]));
    }
    options.cache_file = paths_->FileIndexFile();
    options.usn_state_file = paths_->FileIndexStateFile();
    options.excluded_directories = {paths_->root};
    /* Chat clients keep their entire data tree under the user documents folder
     * and rewrite thumbnails and message databases constantly. Measured on this
     * machine those three directories hold 98.9% of the indexed files and caused
     * a full rebuild every few seconds, while their contents are hash-named
     * caches no one would search for. */
    options.excluded_names = {L"Tencent Files", L"xwechat_files", L"WXWork"};
    files_ = std::make_shared<spot::services::FileIndexService>(std::move(options));
    coordinator_->SetFileSource(files_);
    const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
    const auto pending = std::make_shared<std::atomic<bool>>(false);
    files_->SetChangedHandler(
        [dispatcher, pending, alive = index_alive_, coordinator = coordinator_.get(), self = this] {
            if (pending->exchange(true)) {
                return;
            }
            try {
                if (!dispatcher.TryEnqueue([pending, alive, coordinator, self] {
                        pending->store(false);
                        if (alive->load(std::memory_order_acquire)) {
                            self->RequestContentSync();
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

void AppServices::StartAppIndexing() {
    const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
    const auto alive = index_alive_;
    app_index_worker_ = std::jthread([this, dispatcher, alive](std::stop_token stop) {
        using Catalog = std::vector<spot::services::DiscoveredApp>;
        std::shared_ptr<const Catalog> published;
        bool persisted = false;
        try {
            spot::services::WatchInstalledApps(stop, [&](Catalog apps, bool complete) {
                if (!complete && published) {
                    return; // Keep the last catalog if the Shell namespace is temporarily unavailable.
                }
                const bool changed = !published || *published != apps;
                if (!changed && persisted) {
                    return;
                }
                auto next = std::make_shared<const Catalog>(std::move(apps));
                {
                    const std::lock_guard lock(app_catalog_mutex_);
                    app_catalog_ = next;
                }
                std::vector<spot_item> memory;
                std::vector<spot_index_entry> disk;
                memory.reserve(next->size());
                disk.reserve(next->size());
                for (const auto& app : *next) {
                    spot_item item{};
                    item.id = spot::services::StableAppId(app.target);
                    item.kind = SPOT_ITEM_APP;
                    item.title = spot::interop::View(app.title);
                    item.target = spot::interop::View(app.target);
                    item.keywords = spot::interop::View(app.keywords);
                    memory.push_back(item);
                    disk.push_back({item.id, item.kind, item.title, item.subtitle, item.target, item.keywords, 0, 0});
                }
                const bool invalidate_cache = published && changed;
                if (changed) {
                    const auto status = engine_->replace(memory, next);
                    if (status != SPOT_OK) {
                        SPOT_LOG_WARN("应用内存索引刷新失败（%s）", spot_status_name(status));
                        return;
                    }
                    published = next;
                }
                const bool syncing = complete && index_ != nullptr;
                const auto status = syncing ? index_->replace_kind(SPOT_ITEM_APP, disk) : SPOT_OK;
                persisted = complete && status == SPOT_OK;
                if (syncing && !persisted) {
                    SPOT_LOG_WARN("应用持久化索引刷新失败（%s）", spot_status_name(status));
                }
                if (changed || (syncing && persisted)) {
                    SPOT_LOG_INFO("应用发现完成：%zu 个，目录完整=%d，持久化=%d", next->size(), complete, persisted);
                    dispatcher.TryEnqueue([this, alive, invalidate_cache] {
                        if (!alive->load(std::memory_order_acquire)) {
                            return;
                        }
                        if (invalidate_cache) {
                            cache_->clear();
                        }
                        coordinator_->Refresh();
                    });
                }
            });
        } catch (const std::exception& error) {
            SPOT_LOG_WARN("应用发现线程失败：%s", error.what());
        }
    });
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

    if (history_) {
        const std::uint64_t now = NowUnixSeconds();
        const spot_status query_status = history_->record_query(query_utf8, now);
        const spot_status launch_status =
            history_->record_launch(item.id, item.kind, title_utf8, subtitle_utf8, target_utf8, now);
        if (!spot_status_ok(query_status) || !spot_status_ok(launch_status)) {
            SPOT_LOG_WARN("写入历史失败（查询=%s，启动=%s）", spot_status_name(query_status),
                          spot_status_name(launch_status));
        }
    }
}

winrt::Windows::Foundation::IAsyncOperation<int32_t> AppServices::SaveSearchSettings(
    int max_results, std::optional<std::vector<std::string>> directories,
    std::optional<spot::services::SearchPreferences> search, std::optional<bool> windows_search) {
    InterfaceSettings changes;
    changes.search = search;
    changes.windows_search = windows_search;
    return SaveConfiguration(max_results, std::move(directories), changes);
}

winrt::Windows::Foundation::IAsyncOperation<int32_t> AppServices::SaveInterfaceSettings(InterfaceSettings changes) {
    return SaveConfiguration(std::nullopt, std::nullopt, changes);
}

winrt::Windows::Foundation::IAsyncOperation<int32_t> AppServices::SaveConfiguration(
    std::optional<int> max_results, std::optional<std::vector<std::string>> directories, InterfaceSettings changes) {
    if (max_results && (*max_results < 1 || *max_results > 200)) {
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
    /* 提供商数组归原配置所有：这里只置空指针，随后逐条深拷贝，避免两个配置共享同一块内存。 */
    updated.ai_providers = nullptr;
    updated.ai_provider_count = 0;
    updated.ai_content_dirs = nullptr;
    updated.ai_content_dir_count = 0;
    updated.plugin_enabled_ids = nullptr;
    updated.plugin_enabled_count = 0;
    for (std::size_t i = 0; i < original.ai_provider_count; ++i) {
        const spot_status provider_status = spot_config_add_llm_provider(&updated, &original.ai_providers[i]);
        if (provider_status != SPOT_OK) {
            co_return provider_status;
        }
    }
    for (std::size_t i = 0; i < original.ai_content_dir_count; ++i) {
        const spot_status content_status =
            spot_config_add_ai_content_dir(&updated, spot_str_from_cstr(original.ai_content_dirs[i]));
        if (content_status != SPOT_OK) {
            co_return content_status;
        }
    }
    for (std::size_t i = 0; i < original.plugin_enabled_count; ++i) {
        const spot_status plugin_status =
            spot_config_add_enabled_plugin(&updated, spot_str_from_cstr(original.plugin_enabled_ids[i]));
        if (plugin_status != SPOT_OK && plugin_status != SPOT_ERR_ALREADY_EXISTS) {
            co_return plugin_status;
        }
    }
    updated.max_results = max_results.value_or(original.max_results);
    if (changes.language) {
        std::snprintf(updated.language, sizeof(updated.language), "%s",
                      kLanguageKeys[static_cast<std::size_t>(*changes.language)]);
    }
    if (changes.theme) {
        std::snprintf(updated.theme, sizeof(updated.theme), "%s", ThemeKeyOf(*changes.theme).data());
    }
    if (changes.search) {
        updated.search_apps = changes.search->applications;
        updated.search_files = changes.search->files;
        updated.sort_by_name = changes.search->sort_by_name;
    }
    if (changes.reduce_motion) {
        updated.reduce_motion = *changes.reduce_motion;
    }
    if (changes.windows_search) {
        updated.enable_windows_search = *changes.windows_search ? 1 : 0;
    }
    if (changes.update) {
        const auto& update = *changes.update;
        if (update.channel != "stable" && update.channel != "beta") {
            co_return SPOT_ERR_INVALID_ARGUMENT;
        }
        if (!update.manifest_url.empty() && !update.manifest_url.starts_with("https://")) {
            co_return SPOT_ERR_INVALID_ARGUMENT;
        }
        updated.update_enabled = update.enabled ? 1 : 0;
        std::snprintf(updated.update_channel, sizeof(updated.update_channel), "%s", update.channel.c_str());
        std::snprintf(updated.update_manifest_url, sizeof(updated.update_manifest_url), "%s",
                      update.manifest_url.c_str());
    }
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
        ApplyConfiguration();
        if ((changes.theme || changes.reduce_motion) && theme_changed_) {
            theme_changed_();
        }
        if (changes.language) {
            language_->store(*changes.language, std::memory_order_relaxed);
            if (language_changed_) {
                language_changed_();
            }
            coordinator_->Refresh();
        }
    }
    co_return status;
}

void AppServices::SetAvailableUpdate(std::optional<spot::services::UpdateRelease> release) {
    const std::lock_guard lock(update_mutex_);
    available_update_ = std::move(release);
}

std::optional<spot::services::UpdateRelease> AppServices::available_update() const {
    const std::lock_guard lock(update_mutex_);
    return available_update_;
}

void AppServices::SetExitHandler(std::function<void()> handler) {
    exit_handler_ = std::move(handler);
}

void AppServices::RequestExit() {
    if (exit_handler_) {
        exit_handler_();
    }
}

winrt::Windows::Foundation::IAsyncOperation<int32_t> AppServices::SaveAiSettings(AiSettings changes) {
    if (settings_saving_) {
        co_return SPOT_ERR_CANCELLED;
    }

    auto candidate = std::make_unique<spot::services::ConfigurationManager>(configuration_->path());
    const auto& original = configuration_->config();
    auto& updated = candidate->config();
    updated = original;
    updated.index_dirs = nullptr;
    updated.index_dir_count = 0;
    updated.ai_providers = nullptr;
    updated.ai_provider_count = 0;
    updated.ai_content_dirs = nullptr;
    updated.ai_content_dir_count = 0;
    updated.plugin_enabled_ids = nullptr;
    updated.plugin_enabled_count = 0;
    for (std::size_t i = 0; i < original.index_dir_count; ++i) {
        const spot_status status = spot_config_add_index_dir(&updated, spot_str_from_cstr(original.index_dirs[i]));
        if (status != SPOT_OK) {
            co_return status;
        }
    }
    for (std::size_t i = 0; i < original.ai_provider_count; ++i) {
        const spot_status status = spot_config_add_llm_provider(&updated, &original.ai_providers[i]);
        if (status != SPOT_OK) {
            co_return status;
        }
    }
    for (std::size_t i = 0; i < original.ai_content_dir_count; ++i) {
        const spot_status status =
            spot_config_add_ai_content_dir(&updated, spot_str_from_cstr(original.ai_content_dirs[i]));
        if (status != SPOT_OK) {
            co_return status;
        }
    }
    for (std::size_t i = 0; i < original.plugin_enabled_count; ++i) {
        const spot_status status =
            spot_config_add_enabled_plugin(&updated, spot_str_from_cstr(original.plugin_enabled_ids[i]));
        if (status != SPOT_OK && status != SPOT_ERR_ALREADY_EXISTS) {
            co_return status;
        }
    }

    if (changes.remove_provider) {
        spot_config_remove_llm_provider(&updated, spot_str_from_cstr(changes.remove_provider->c_str()));
        if (changes.remove_provider == updated.ai_active_provider) {
            updated.ai_active_provider[0] = '\0';
        }
    }
    if (changes.upsert_provider) {
        const spot_status status = spot_config_add_llm_provider(&updated, &*changes.upsert_provider);
        if (status != SPOT_OK) {
            co_return status;
        }
    }
    if (changes.active_provider) {
        std::snprintf(updated.ai_active_provider, sizeof(updated.ai_active_provider), "%s",
                      changes.active_provider->c_str());
    }
    if (changes.semantic_enabled) {
        updated.ai_semantic_enabled = *changes.semantic_enabled ? 1 : 0;
    }
    if (changes.upload_consent) {
        updated.ai_upload_consent = *changes.upload_consent ? 1 : 0;
    }
    if (changes.include_apps) {
        updated.ai_context_apps = *changes.include_apps ? 1 : 0;
    }
    if (changes.candidates) {
        updated.ai_context_candidates = *changes.candidates;
    }
    if (changes.content_enabled) {
        updated.ai_embeddings_enabled = *changes.content_enabled ? 1 : 0;
    }
    if (changes.embedding_model) {
        std::snprintf(updated.ai_embedding_model, sizeof(updated.ai_embedding_model), "%s",
                      changes.embedding_model->c_str());
    }
    if (changes.content_dirs) {
        spot_config_clear_ai_content_dirs(&updated);
        for (const auto& directory : *changes.content_dirs) {
            const spot_status status = spot_config_add_ai_content_dir(&updated, spot_str_from_cstr(directory.c_str()));
            if (status != SPOT_OK) {
                co_return status;
            }
        }
    }
    if (changes.web_search_enabled) {
        updated.ai_web_search_enabled = *changes.web_search_enabled ? 1 : 0;
    }
    if (changes.web_search_summary) {
        updated.ai_web_search_summary = *changes.web_search_summary ? 1 : 0;
    }
    if (changes.plugin_toggle) {
        const spot_status toggle =
            changes.plugin_toggle->second
                ? spot_config_add_enabled_plugin(&updated, spot_str_from_cstr(changes.plugin_toggle->first.c_str()))
                : spot_config_remove_enabled_plugin(&updated, spot_str_from_cstr(changes.plugin_toggle->first.c_str()));
        if (toggle != SPOT_OK && toggle != SPOT_ERR_ALREADY_EXISTS && toggle != SPOT_ERR_NOT_FOUND) {
            co_return toggle;
        }
    }
    /* 开启语义搜索必然意味着同意上传：没有授权时强制关闭，避免静默外发。 */
    if (updated.ai_upload_consent == 0) {
        updated.ai_semantic_enabled = 0;
    }

    const winrt::apartment_context ui;
    const auto alive = index_alive_;
    settings_saving_ = true;
    co_await winrt::resume_background();
    spot_status status = SPOT_OK;
    try {
        if (changes.credential && credentials_) {
            status = credentials_->Write(spot::platform::Credential{
                .target = changes.credential->first, .user = {}, .secret = changes.credential->second});
        }
        if (status == SPOT_OK) {
            status = candidate->Save();
        }
    } catch (const std::exception& error) {
        SPOT_LOG_WARN("ai settings save failed: %s", error.what());
        status = SPOT_ERR_INTERNAL;
    }
    co_await ui;
    settings_saving_ = false;
    if (!alive->load(std::memory_order_acquire)) {
        co_return SPOT_ERR_CANCELLED;
    }
    if (status == SPOT_OK) {
        configuration_ = std::move(candidate);
        ApplyAiConfiguration();
        ApplyPluginConfiguration();
    }
    co_return status;
}

std::vector<spot::services::PluginDescriptor> AppServices::DiscoveredPlugins() const {
    if (!plugin_host_) {
        return {};
    }
    return plugin_host_->Discovered();
}

bool AppServices::IsPluginEnabled(std::string_view id) const {
    return plugin_host_ && plugin_host_->IsEnabled(id);
}

spot_status AppServices::RescanPlugins() {
    if (!paths_) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (!plugin_host_) {
        plugin_host_ = spot::services::CreatePluginHost();
    }
    const spot_status status = plugin_host_->Scan(spot::platform::ToUtf8(paths_->plugin_dir.native()));
    if (status != SPOT_OK) {
        SPOT_LOG_WARN("插件扫描失败（%s）", spot_status_name(status));
        return status;
    }
    ApplyPluginConfiguration();
    return SPOT_OK;
}

void AppServices::InitializePlugins() {
    if (!paths_ || !configuration_ || !coordinator_) {
        return;
    }
    const auto& directory = paths_->plugin_dir;
    std::error_code error;
    if (!std::filesystem::is_directory(directory, error)) {
        return;
    }
    /* 空目录零开销：不创建宿主、不加载 DLL、不注册 L3 搜索源。 */
    bool has_plugin_file = false;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (error) {
            break;
        }
        if (!entry.is_regular_file(error)) {
            continue;
        }
        std::wstring extension = entry.path().extension().native();
        for (wchar_t& ch : extension) {
            if (ch >= L'A' && ch <= L'Z') {
                ch = static_cast<wchar_t>(ch - L'A' + L'a');
            }
        }
        if (extension == L".dll") {
            has_plugin_file = true;
            break;
        }
    }
    if (!has_plugin_file) {
        return;
    }
    plugin_host_ = spot::services::CreatePluginHost();
    const spot_status status = plugin_host_->Scan(spot::platform::ToUtf8(directory.native()));
    if (status != SPOT_OK) {
        SPOT_LOG_WARN("插件扫描失败（%s）", spot_status_name(status));
    }
    ApplyPluginConfiguration();
}

void AppServices::ApplyPluginConfiguration() {
    if (!plugin_host_ || !configuration_ || !coordinator_) {
        return;
    }
    const auto& config = configuration_->config();
    for (const auto& descriptor : plugin_host_->Discovered()) {
        const bool desired = spot_config_has_enabled_plugin(&config, spot_str_from_cstr(descriptor.id.c_str())) != 0;
        const bool current = plugin_host_->IsEnabled(descriptor.id);
        if (desired && !current) {
            const spot_status status = plugin_host_->Enable(descriptor.id);
            if (status != SPOT_OK) {
                SPOT_LOG_WARN("启用插件失败：%s（%s）", descriptor.id.c_str(), spot_status_name(status));
            }
        } else if (!desired && current) {
            plugin_host_->Disable(descriptor.id);
        }
    }
    UpdatePluginSourceRegistration();
}

void AppServices::UpdatePluginSourceRegistration() {
    if (!coordinator_) {
        return;
    }
    const bool any = plugin_host_ && plugin_host_->HasEnabledPlugins();
    if (any && !plugin_source_) {
        plugin_source_ = std::make_shared<spot::services::PluginSearchSource>(*plugin_host_);
        /* 插件是本地即时来源：排在 Windows Search/网络搜索之前，避免命令结果被网络等待拖后。 */
        coordinator_->AddDeepSource(plugin_source_, /*run_first=*/true);
    } else if (!any && plugin_source_) {
        coordinator_->RemoveDeepSource("plugins");
        plugin_source_.reset();
    }
}

void AppServices::ApplyConfiguration() {
    if (!configuration_ || !coordinator_) {
        return;
    }
    const auto& config = configuration_->config();
    /* 日志等级与 Windows Search 开关热生效，无需重启。 */
    spot::platform::SetLogLevel(config.log_level);
    /* Windows Search 只补充文件结果：文件来源关闭时一并停用，避免无谓的索引查询。 */
    ApplyWindowsSearchSource(config.enable_windows_search != 0 && config.search_files != 0);

    const auto limit = static_cast<std::size_t>(config.max_results);
    const spot::services::SearchPreferences preferences{config.search_apps != 0, config.search_files != 0,
                                                        config.sort_by_name != 0};
    coordinator_->SetMaxResults(limit);
    coordinator_->SetPreferences(preferences);
    ApplyAiConfiguration();
    ApplyPluginConfiguration();
    coordinator_->Refresh();
}

spot_status AppServices::ReloadConfiguration() {
    if (!configuration_) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    const spot_status status = configuration_->Reload();
    if (status == SPOT_OK) {
        language_->store(ParseLanguage(configuration_->config().language), std::memory_order_relaxed);
        ApplyConfiguration();
        if (language_changed_) {
            language_changed_();
        }
        if (theme_changed_) {
            theme_changed_();
        }
    }
    return status;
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

LanguageChoice AppServices::language() const noexcept {
    return language_->load(std::memory_order_relaxed);
}

void AppServices::SetLanguageChangedHandler(std::function<void()> handler) {
    language_changed_ = std::move(handler);
}

void AppServices::SetThemeChangedHandler(std::function<void()> handler) {
    theme_changed_ = std::move(handler);
}

} // namespace SpotSearching
