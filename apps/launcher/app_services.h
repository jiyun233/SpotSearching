#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <winrt/Windows.Foundation.h>

#include "spot/core/interop.hpp"
#include "spot/platform/paths.h"
#include "spot/platform/shell_events.h"
#include "spot/services/configuration_manager.h"
#include "spot/services/file_index_service.h"
#include "spot/services/search_coordinator.h"
#include "spot/ui/launcher_view_model.h"
#include "spot/ui/strings.h"
#include "theme.h"

/*
 * 进程级服务容器。启动时由 App 初始化，窗口通过 Instance() 取依赖。
 * 之所以不在 XAML 类型上开构造函数参数，是为了让 WinUI 的 XAML 激活路径保持默认构造。
 * 所有成员只在 UI 线程访问。
 */
namespace SpotSearching {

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

    const std::vector<std::filesystem::path>& default_index_directories() const noexcept {
        return default_index_directories_;
    }
    spot::services::FileIndexService* files() noexcept {
        return files_.get();
    }
    winrt::Windows::Foundation::IAsyncOperation<int32_t> SaveSearchSettings(
        int max_results, std::optional<std::vector<std::string>> directories = std::nullopt);

    /* L0 学习回路：用户选中某条结果后写回查询缓存。 */
    void RecordInvocation(std::wstring_view query, const spot::ui::LauncherItem& item);

    /*
     * 应用新的全局快捷键：解析 → 注册 → 写配置。
     * 解析失败或注册被占用时返回 false，配置保持不变。
     */
    bool ApplyHotkey(std::wstring_view text);

    /* 当前主题（来自配置，未知值按「跟随系统」处理）。 */
    ThemeChoice theme() const noexcept;

    /* 写入配置并通知外壳重刷所有窗口；窗口侧只负责把选择翻译成 ElementTheme。 */
    bool ApplyTheme(ThemeChoice choice);

    void SetThemeChangedHandler(std::function<void()> handler);

  private:
    AppServices();

    /* P3：后台发现开始菜单/App Paths 应用并灌入 L1 索引（不阻塞启动）。 */
    struct IndexTask;
    static void RunIndexTask(void* user, const spot_cancel_source* cancel);
    void StartAppIndexing();
    void IndexInstalledApps();

    spot::ui::Strings strings_;
    std::unique_ptr<spot::platform::AppPaths> paths_;
    std::unique_ptr<spot::services::ConfigurationManager> configuration_;
    /* 引擎条目借用这里的字符串：必须在 engine_ 之前声明，析构晚于引擎。 */
    std::vector<std::string> index_storage_;
    std::shared_ptr<std::atomic<bool>> index_alive_;
    std::unique_ptr<spot::interop::Engine> engine_;
    std::unique_ptr<spot::interop::QueryCache> cache_;
    std::unique_ptr<spot::interop::SqliteIndex> index_;
    std::vector<std::filesystem::path> default_index_directories_;
    std::shared_ptr<spot::services::FileIndexService> files_;
    std::shared_ptr<spot::interop::ThreadPool> pool_;
    std::unique_ptr<spot::services::SearchCoordinator> coordinator_;
    std::shared_ptr<spot::ui::LauncherViewModel> launcher_;
    std::function<void()> theme_changed_;
    bool settings_saving_ = false;
    /* 声明在最后：析构时最先停止托盘消息线程，避免回调再触碰已销毁的服务。 */
    spot::platform::ShellEvents shell_events_;
};

} // namespace SpotSearching
