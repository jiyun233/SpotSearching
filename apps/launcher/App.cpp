#include "shell_common.h"

#include "App.h"

#include <winrt/Microsoft.UI.Xaml.Controls.h>

#include "app_services.h"
#include "spot/common/log.h"
#include "spot/platform/utf.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace winrt::SpotSearching::implementation {
namespace {

std::string ToUtf8(hstring const& text) {
    return spot::platform::ToUtf8(std::wstring_view{text.c_str(), text.size()});
}

/* 日志尚未就绪时（AppServices 失败）把原因落到 %TEMP%，否则启动崩溃完全无声。 */
void WriteStartupError(std::wstring_view text) {
    wchar_t temp[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, temp);
    if (length == 0 || length >= MAX_PATH) {
        return;
    }
    std::wstring path{temp, length};
    path += L"SpotSearching.startup.log";

    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    const std::string utf8 = spot::platform::ToUtf8(text) + "\r\n";
    DWORD written = 0;
    WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    CloseHandle(file);
}

} // namespace

App::App() {
    /* 运行时 XAML 没有 XAML 编译器生成的元数据提供器，这里显式交给 WinUI 自带的实现。 */
    try {
        XamlTypeInfo::XamlControlsXamlMetaDataProvider::Initialize();
        metadata_provider_ = XamlTypeInfo::XamlControlsXamlMetaDataProvider{};
    } catch (hresult_error const& error) {
        WriteStartupError(L"元数据提供器初始化失败: " + std::wstring{error.message().c_str()});
    }
}

Markup::IXamlType App::GetXamlType(winrt::Windows::UI::Xaml::Interop::TypeName const& type) {
    return metadata_provider_.GetXamlType(type);
}

Markup::IXamlType App::GetXamlType(hstring const& full_name) {
    return metadata_provider_.GetXamlType(full_name);
}

com_array<Markup::XmlnsDefinition> App::GetXmlnsDefinitions() {
    return metadata_provider_.GetXmlnsDefinitions();
}

void App::ApplyThemeResources() {
    /* 运行时 XAML 不会自动带入控件样式：把 WinUI 的主题字典合并进应用资源。 */
    auto resources = Resources();
    if (!resources) {
        resources = ResourceDictionary{};
        Resources(resources);
    }
    resources.MergedDictionaries().Append(Controls::XamlControlsResources{});
}

bool App::EnsureSingleInstance() {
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

void App::OnLaunched(LaunchActivatedEventArgs const&) {
    if (!EnsureSingleInstance()) {
        Exit();
        return;
    }

    try {
        ApplyThemeResources();

        /* 启动顺序：路径 → 日志 → 配置 → 服务 → 窗口。 */
        ::SpotSearching::AppServices::Instance();
        launcher_ = winrt::make_self<::SpotSearching::LauncherWindow>();
    } catch (hresult_error const& error) {
        const std::string message = ToUtf8(error.message());
        SPOT_LOG_CRITICAL("界面载入失败（0x%08X）：%s", static_cast<unsigned>(error.code().value), message.c_str());
        WriteStartupError(L"界面载入失败: " + std::wstring{error.message().c_str()});
        Exit();
        return;
    } catch (std::exception const& error) {
        WriteStartupError(L"启动失败: " + spot::platform::FromUtf8(error.what()));
        Exit();
        return;
    }

    launcher_->Activate();
}

} // namespace winrt::SpotSearching::implementation
