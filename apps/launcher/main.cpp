#include "shell_common.h"

#include <string>

#include "App.h"
#include "spot/common/version.h"
#include "spot/platform/diagnostics.h"
#include "spot/platform/paths.h"
#include "spot/platform/shell.h"
#include "spot/platform/shell_events.h"

/*
 * 进程入口：WinUI 3 桌面应用要求先初始化单线程套间，再交给 Application::Start 跑消息循环。
 * 没有 XAML 代码生成，所以入口由本文件提供（原 App.g.cpp 里的 wWinMain）。
 */
int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int) {
    /* 崩溃处理要在任何可能失败的初始化之前装好。 */
    try {
        const auto paths = spot::platform::AppPaths::Resolve();
        spot::platform::InstallCrashHandler(paths, SPOT_VERSION_STRING);
    } catch (...) {
        OutputDebugStringW(L"SpotSearching: crash handler unavailable.\n");
    }

    const bool startup = arguments && arguments == spot::platform::kStartupArgument;
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, L"SpotSearching.Launcher.SingleInstance");
    const DWORD mutex_status = GetLastError();
    const winrt::handle instance{mutex};
    if (!instance) {
        OutputDebugStringW(L"SpotSearching: could not create the single-instance mutex.\n");
        return 1;
    }
    if (mutex_status == ERROR_ALREADY_EXISTS) {
        return startup || spot::platform::ShellEvents::RequestLauncherActivation() ? 0 : 1;
    }

    try {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        winrt::Microsoft::UI::Xaml::Application::Start(
            [startup](auto&&) { winrt::make<winrt::SpotSearching::implementation::App>(startup); });
    } catch (winrt::hresult_error const& error) {
        /* 尚未建立日志，只能输出到调试器；0x8007xxxx 多与 WindowsAppSDK 运行库部署有关。 */
        const std::wstring text = L"SpotSearching 启动失败（0x" + std::to_wstring(error.code().value) + L"）：" +
                                  error.message().c_str() + L"\n";
        OutputDebugStringW(text.c_str());
        return 1;
    } catch (...) {
        OutputDebugStringW(L"SpotSearching 启动失败：未知异常\n");
        return 1;
    }
    return 0;
}
