#pragma once

#include <memory>
#include <string_view>

#include "spot/core/interop.hpp"
#include "spot/platform/paths.h"
#include "spot/services/configuration_manager.h"
#include "spot/services/search_coordinator.h"
#include "spot/ui/launcher_view_model.h"
#include "spot/ui/strings.h"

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

    /* L0 学习回路：用户选中某条结果后写回查询缓存。 */
    void RecordInvocation(std::wstring_view query, const spot::ui::LauncherItem& item);

  private:
    AppServices();

    spot::ui::Strings strings_;
    std::unique_ptr<spot::platform::AppPaths> paths_;
    std::unique_ptr<spot::services::ConfigurationManager> configuration_;
    std::unique_ptr<spot::interop::Engine> engine_;
    std::unique_ptr<spot::interop::QueryCache> cache_;
    std::shared_ptr<spot::interop::ThreadPool> pool_;
    std::unique_ptr<spot::services::SearchCoordinator> coordinator_;
    std::shared_ptr<spot::ui::LauncherViewModel> launcher_;
};

} // namespace SpotSearching
