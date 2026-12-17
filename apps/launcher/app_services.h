#pragma once

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <winrt/Windows.Foundation.h>

#include "spot/config/config.h"
#include "spot/core/interop.hpp"
#include "spot/common/log.h"
#include "spot/platform/credential_store.h"
#include "spot/platform/http_client.h"
#include "spot/platform/paths.h"
#include "spot/platform/shell_events.h"
#include "spot/services/ai_service.h"
#include "spot/services/configuration_manager.h"
#include "spot/services/embedding_search.h"
#include "spot/services/file_index_service.h"
#include "spot/services/plugin_host.h"
#include "spot/services/search_coordinator.h"
#include "spot/services/semantic_search.h"
#include "spot/services/update_service.h"
#include "spot/services/web_search.h"
#include "spot/services/windows_search_source.h"
#include "spot/ui/launcher_view_model.h"
#include "spot/ui/strings.h"
#include "theme.h"

/*
 * 进程级服务容器。启动时由 App 初始化，窗口通过 Instance() 取依赖。
 * 之所以不在 XAML 类型上开构造函数参数，是为了让 WinUI 的 XAML 激活路径保持默认构造。
 * 索引由后台线程刷新，窗口与设置状态由 UI 线程管理。
 */
namespace SpotSearching {

enum class LanguageChoice { System, English, Chinese };

struct UpdateSettings {
    bool enabled = true;
    std::string channel = "stable";
    std::string manifest_url;
};

struct InterfaceSettings {
    std::optional<LanguageChoice> language;
    std::optional<ThemeChoice> theme;
    std::optional<bool> reduce_motion;
    std::optional<spot::services::SearchPreferences> search;
    std::optional<bool> windows_search;
    std::optional<UpdateSettings> update;
};

/* AI 设置的一次变更；未设置的字段保持不变。 */
struct AiSettings {
    std::optional<bool> semantic_enabled;
    std::optional<bool> upload_consent;
    std::optional<int> candidates;
    std::optional<bool> include_apps;
    std::optional<std::string> active_provider;
    std::optional<spot_llm_provider> upsert_provider;
    std::optional<std::string> remove_provider;
    std::optional<std::pair<std::string, std::string>> credential; /* 凭据目标名, 密钥 */
    /* F25 内容向量索引设置；content_dirs 为整表替换。 */
    std::optional<bool> content_enabled;
    std::optional<std::string> embedding_model;
    std::optional<std::vector<std::string>> content_dirs;
    /* F26 网络搜索开关与 AI 摘要开关。 */
    std::optional<bool> web_search_enabled;
    std::optional<bool> web_search_summary;
    /* F27 插件启停切换：id + 是否启用。 */
    std::optional<std::pair<std::string, bool>> plugin_toggle;
};

class AppServices {
  public:
    static AppServices& Instance();

    /* 显式销毁：确保 coordinator / 线程池先于日志与静态对象析构。 */
    static void Teardown();

    AppServices(const AppServices&) = delete;
    AppServices& operator=(const AppServices&) = delete;

    /* 公开析构：unique_ptr 的默认删除器需要访问权限；构造仍然只在 Instance() 内部。 */
    ~AppServices();

    spot::ui::Strings& strings() noexcept {
        return strings_;
    }
    spot::services::ConfigurationManager& configuration() noexcept {
        return *configuration_;
    }
    spot::services::SearchCoordinator& coordinator() noexcept {
        return *coordinator_;
    }
    const std::shared_ptr<spot::ui::LauncherViewModel>& launcher() const noexcept {
        return launcher_;
    }
    spot::platform::ShellEvents& shell_events() noexcept {
        return shell_events_;
    }
    spot::interop::SqliteIndex* index() noexcept {
        return index_.get();
    }
    spot::interop::History* history() noexcept {
        return history_.get();
    }

    const std::vector<std::filesystem::path>& default_index_directories() const noexcept {
        return default_index_directories_;
    }
    spot::services::FileIndexService* files() noexcept {
        return files_.get();
    }
    winrt::Windows::Foundation::IAsyncOperation<int32_t> SaveSearchSettings(
        int max_results, std::optional<std::vector<std::string>> directories,
        std::optional<spot::services::SearchPreferences> search = std::nullopt,
        std::optional<bool> windows_search = std::nullopt);

    winrt::Windows::Foundation::IAsyncOperation<int32_t> SaveInterfaceSettings(InterfaceSettings changes);

    /* 保存 AI/网络/插件设置并重建 Provider、语义搜索与插件搜索源。 */
    winrt::Windows::Foundation::IAsyncOperation<int32_t> SaveAiSettings(AiSettings changes);
    spot::services::SemanticSearchService* semantic() noexcept {
        return semantic_.get();
    }
    spot::services::WebSearchService* web_search() noexcept {
        return web_search_.get();
    }
    std::shared_ptr<spot::services::UpdateService> updates() const noexcept {
        return updates_;
    }

    /* 后台操作在每次切回 UI 线程后用它确认服务容器仍然存活。 */
    std::shared_ptr<std::atomic<bool>> alive_token() const noexcept {
        return service_alive_;
    }

    /* 自动检查发现的新版本；UI 只读展示，安装由用户显式触发。 */
    void SetAvailableUpdate(std::optional<spot::services::UpdateRelease> release);
    std::optional<spot::services::UpdateRelease> available_update() const;

    /* F27 插件列表与扫描（空目录时不创建宿主、不加载任何 DLL）。 */
    std::vector<spot::services::PluginDescriptor> DiscoveredPlugins() const;
    spot_status RescanPlugins();
    bool IsPluginEnabled(std::string_view id) const;
    LanguageChoice language() const noexcept;
    const spot::platform::AppPaths& paths() const noexcept {
        return *paths_;
    }
    void SetLanguageChangedHandler(std::function<void()> handler);

    /* L0 学习回路：用户选中某条结果后写回查询缓存。 */
    void RecordInvocation(std::wstring_view query, const spot::ui::LauncherItem& item);

    /*
     * 应用新的全局快捷键：解析 → 注册 → 写配置。
     * 解析失败或注册被占用时返回 false，配置保持不变。
     */
    bool ApplyHotkey(std::wstring_view text);

    /* 从设置页等位置请求正常退出（托盘、窗口、查询缓存都走 App::ExitApp）。 */
    void SetExitHandler(std::function<void()> handler);
    void RequestExit();

    /* 当前主题（来自配置，未知值按「跟随系统」处理）。 */
    ThemeChoice theme() const noexcept;

    /* 写入配置并通知外壳重刷所有窗口；窗口侧只负责把选择翻译成 ElementTheme。 */
    void SetThemeChangedHandler(std::function<void()> handler);

    /* 从磁盘重新读取配置并热生效；失败时保留当前配置。 */
    spot_status ReloadConfiguration();

  private:
    AppServices();

    void StartAppIndexing();
    void StartFileIndexing();
    void ApplyWindowsSearchSource(bool enabled);
    void ApplyAiConfiguration();
    void ApplyConfiguration();
    void PersistQueryCache();
    void RequestContentSync();
    void ContentSyncLoop(std::stop_token stop);
    void InitializePlugins();
    void ApplyPluginConfiguration();
    void UpdatePluginSourceRegistration();

    winrt::Windows::Foundation::IAsyncOperation<int32_t> SaveConfiguration(
        std::optional<int> max_results, std::optional<std::vector<std::string>> directories, InterfaceSettings changes);
    std::shared_ptr<std::atomic<LanguageChoice>> language_;
    spot::ui::Strings strings_;
    std::unique_ptr<spot::platform::AppPaths> paths_;
    std::unique_ptr<spot::services::ConfigurationManager> configuration_;
    std::shared_ptr<std::atomic<bool>> index_alive_;
    std::unique_ptr<spot::interop::Engine> engine_;
    std::unique_ptr<spot::interop::QueryCache> cache_;
    std::unique_ptr<spot::interop::SqliteIndex> index_;
    std::unique_ptr<spot::interop::History> history_;
    std::shared_ptr<spot::services::WindowsSearchSource> windows_search_;
    std::vector<std::filesystem::path> default_index_directories_;
    std::shared_ptr<spot::services::FileIndexService> files_;
    std::unique_ptr<spot::services::AiService> ai_;
    std::shared_ptr<spot::services::SemanticSearchService> semantic_;
    std::shared_ptr<spot::services::EmbeddingSearchService> embedding_;
    std::shared_ptr<spot::services::WebSearchService> web_search_;
    std::unique_ptr<spot::services::PluginHost> plugin_host_;
    std::shared_ptr<spot::services::PluginSearchSource> plugin_source_;
    std::jthread content_sync_worker_;
    std::mutex content_sync_mutex_;
    std::condition_variable content_sync_cv_;
    bool content_sync_requested_ = false;
    bool content_sync_busy_ = false;
    std::shared_ptr<spot::interop::CancelSource> content_sync_cancel_;
    std::shared_ptr<spot::platform::HttpClient> http_;
    std::shared_ptr<spot::platform::CredentialStore> credentials_;
    std::shared_ptr<spot::services::UpdateService> updates_;
    std::shared_ptr<std::atomic<bool>> service_alive_;
    mutable std::mutex update_mutex_;
    std::optional<spot::services::UpdateRelease> available_update_;
    std::mutex app_catalog_mutex_;
    std::shared_ptr<const std::vector<spot::services::DiscoveredApp>> app_catalog_;
    std::shared_ptr<spot::interop::ThreadPool> pool_;
    std::unique_ptr<spot::services::SearchCoordinator> coordinator_;
    std::shared_ptr<spot::ui::LauncherViewModel> launcher_;
    std::jthread app_index_worker_;
    std::function<void()> theme_changed_;
    std::function<void()> language_changed_;
    std::function<void()> exit_handler_;
    bool settings_saving_ = false;
    /* 声明在最后：析构时最先停止托盘消息线程，避免回调再触碰已销毁的服务。 */
    spot::platform::ShellEvents shell_events_;
};

} // namespace SpotSearching
