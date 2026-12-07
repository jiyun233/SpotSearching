#include "pch.h"

#include "App.xaml.h"

#include "LauncherWindow.xaml.h"
#include "app_services.h"

#if __has_include("App.g.cpp")
#include "App.g.cpp"
#endif

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace winrt::SpotSearching::implementation {

App::App()
{
    InitializeComponent();

#if defined _DEBUG && !defined DISABLE_XAML_GENERATED_BREAK_ON_UNHANDLED_EXCEPTION
    UnhandledException([](IInspectable const &, UnhandledExceptionEventArgs const &e) {
        if (IsDebuggerPresent()) {
            auto const message = e.Message();
            (void)message;
            __debugbreak();
        }
    });
#endif
}

bool App::EnsureSingleInstance()
{
    /* P2：已存在实例时应激活旧窗口，当前实现为直接退出。 */
    single_instance_mutex_ = CreateMutexW(nullptr, TRUE, L"SpotSearching.Launcher.SingleInstance");
    if (single_instance_mutex_ == nullptr) {
        return true;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(single_instance_mutex_);
        single_instance_mutex_ = nullptr;
        return false;
    }
    return true;
}

void App::OnLaunched(LaunchActivatedEventArgs const &)
{
    if (!EnsureSingleInstance()) {
        Exit();
        return;
    }

    /* 启动顺序：路径 → 日志 → 配置 → 服务 → 窗口。 */
    ::SpotSearching::AppServices::Instance();

    window_ = make<LauncherWindow>();
    window_.Closed([](Window const &, WindowEventArgs const &) {
        ::SpotSearching::AppServices::Teardown();
    });
    window_.Activate();
}

} // namespace winrt::SpotSearching::implementation
