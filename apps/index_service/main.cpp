#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

#include "spot/common/log.h"
#include "spot/common/status.h"
#include "spot/platform/logging.h"
#include "spot/platform/privileged_index.h"

namespace {
std::atomic<bool> g_stop{false};
SERVICE_STATUS_HANDLE g_status_handle = nullptr;
SERVICE_STATUS g_status{};

/* The service runs outside the launcher, so it keeps its own log next to its
 * USN state instead of the per-user application log. */
std::filesystem::path ServiceLogFile() {
    std::wstring buffer(MAX_PATH, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"ProgramData", buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return {};
    }
    buffer.resize(length);
    return std::filesystem::path{buffer} / L"SpotSearching" / L"index_service.log";
}

void StartLogging() {
    const std::filesystem::path file = ServiceLogFile();
    if (!file.empty()) {
        spot::platform::InitLogging(file, SPOT_LOG_LEVEL_INFO);
    }
}

void ReportState(DWORD state, DWORD exit_code = 0) {
    if (g_status_handle == nullptr) {
        return;
    }
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = state;
    g_status.dwWin32ExitCode = exit_code;
    g_status.dwWaitHint = 3000;
    g_status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    g_status.dwCheckPoint = state == SERVICE_RUNNING || state == SERVICE_STOPPED ? 0 : 1;
    SetServiceStatus(g_status_handle, &g_status);
}

DWORD WINAPI ServiceControl(DWORD control, DWORD event_type, LPVOID event_data, LPVOID context) {
    (void)event_type;
    (void)event_data;
    (void)context;
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        ReportState(SERVICE_STOP_PENDING);
        g_stop.store(true, std::memory_order_release);
    }
    return NO_ERROR;
}

void WINAPI ServiceMain(DWORD argc, LPWSTR* argv) {
    (void)argc;
    (void)argv;
    StartLogging();
    g_status_handle =
        RegisterServiceCtrlHandlerExW(spot::platform::kPrivilegedIndexServiceName, ServiceControl, nullptr);
    if (g_status_handle == nullptr) {
        return;
    }
    ReportState(SERVICE_START_PENDING);
    ReportState(SERVICE_RUNNING);
    const spot_status status = spot::platform::ServePrivilegedIndex(g_stop);
    ReportState(SERVICE_STOPPED, status == SPOT_OK ? 0 : 1);
    spot::platform::ShutdownLogging();
}

BOOL WINAPI ConsoleControl(DWORD control) {
    if (control == CTRL_C_EVENT || control == CTRL_BREAK_EVENT || control == CTRL_CLOSE_EVENT ||
        control == CTRL_SHUTDOWN_EVENT) {
        g_stop.store(true, std::memory_order_release);
        return TRUE;
    }
    return FALSE;
}

void PrintUsage() {
    std::wprintf(L"SpotSearchingIndexService\n"
                 L"  (no arguments)  run as a Windows service (started by SCM)\n"
                 L"  --console       run the index service in the foreground\n"
                 L"  --install       register and start the service (requires administrator)\n"
                 L"  --uninstall     stop and remove the service (requires administrator)\n"
                 L"  --status        print the service state\n");
}

std::wstring ExecutablePath() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size() - 1) {
            buffer.resize(length);
            return buffer;
        }
        buffer.resize(buffer.size() * 2);
    }
}

void PrintWindowsError(const wchar_t* action, DWORD error) {
    std::wprintf(L"%ls failed (Win32 error %lu)\n", action, error);
}

int InstallService() {
    const std::wstring path = ExecutablePath();
    if (path.empty()) {
        PrintWindowsError(L"GetModuleFileNameW", GetLastError());
        return 1;
    }
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (manager == nullptr) {
        PrintWindowsError(L"OpenSCManagerW", GetLastError());
        return 1;
    }
    const std::wstring command = L"\"" + path + L"\"";
    SC_HANDLE service =
        CreateServiceW(manager, spot::platform::kPrivilegedIndexServiceName, L"SpotSearching Index Service",
                       SERVICE_START | SERVICE_QUERY_STATUS, SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START,
                       SERVICE_ERROR_NORMAL, command.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
    if (service == nullptr && GetLastError() == ERROR_SERVICE_EXISTS) {
        service =
            OpenServiceW(manager, spot::platform::kPrivilegedIndexServiceName, SERVICE_START | SERVICE_QUERY_STATUS);
    }
    if (service == nullptr) {
        const DWORD error = GetLastError();
        CloseServiceHandle(manager);
        PrintWindowsError(L"CreateServiceW", error);
        return 1;
    }
    const BOOL started = StartServiceW(service, 0, nullptr);
    const DWORD start_error = started ? ERROR_SUCCESS : GetLastError();
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    if (!started && start_error != ERROR_SERVICE_ALREADY_RUNNING) {
        PrintWindowsError(L"StartServiceW", start_error);
        return 1;
    }
    std::wprintf(L"Index service installed and started.\n");
    return 0;
}

int UninstallService() {
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (manager == nullptr) {
        PrintWindowsError(L"OpenSCManagerW", GetLastError());
        return 1;
    }
    SC_HANDLE service = OpenServiceW(manager, spot::platform::kPrivilegedIndexServiceName,
                                     SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (service == nullptr) {
        const DWORD error = GetLastError();
        CloseServiceHandle(manager);
        PrintWindowsError(L"OpenServiceW", error);
        return 1;
    }
    SERVICE_STATUS status{};
    if (ControlService(service, SERVICE_CONTROL_STOP, &status)) {
        for (int i = 0; i < 50; ++i) {
            SERVICE_STATUS_PROCESS process_status{};
            DWORD needed = 0;
            if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&process_status),
                                      sizeof(process_status), &needed) ||
                process_status.dwCurrentState == SERVICE_STOPPED) {
                break;
            }
            Sleep(100);
        }
    }
    const BOOL deleted = DeleteService(service);
    const DWORD delete_error = deleted ? ERROR_SUCCESS : GetLastError();
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    if (!deleted) {
        PrintWindowsError(L"DeleteService", delete_error);
        return 1;
    }
    std::wprintf(L"Index service removed.\n");
    return 0;
}

int ServiceStatus() {
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (manager == nullptr) {
        PrintWindowsError(L"OpenSCManagerW", GetLastError());
        return 1;
    }
    SC_HANDLE service = OpenServiceW(manager, spot::platform::kPrivilegedIndexServiceName, SERVICE_QUERY_STATUS);
    if (service == nullptr) {
        const DWORD error = GetLastError();
        CloseServiceHandle(manager);
        PrintWindowsError(L"OpenServiceW", error);
        return 1;
    }
    SERVICE_STATUS_PROCESS status{};
    DWORD needed = 0;
    if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status),
                              &needed)) {
        const DWORD error = GetLastError();
        CloseServiceHandle(service);
        CloseServiceHandle(manager);
        PrintWindowsError(L"QueryServiceStatusEx", error);
        return 1;
    }
    const wchar_t* state = L"unknown";
    switch (status.dwCurrentState) {
    case SERVICE_STOPPED:
        state = L"stopped";
        break;
    case SERVICE_START_PENDING:
        state = L"start-pending";
        break;
    case SERVICE_STOP_PENDING:
        state = L"stop-pending";
        break;
    case SERVICE_RUNNING:
        state = L"running";
        break;
    case SERVICE_CONTINUE_PENDING:
        state = L"continue-pending";
        break;
    case SERVICE_PAUSE_PENDING:
        state = L"pause-pending";
        break;
    case SERVICE_PAUSED:
        state = L"paused";
        break;
    default:
        break;
    }
    std::wprintf(L"Index service state: %ls\n", state);
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return 0;
}

int ConsoleMode() {
    g_stop.store(false, std::memory_order_release);
    StartLogging();
    SetConsoleCtrlHandler(ConsoleControl, TRUE);
    std::wprintf(L"Index service running in console mode. Press Ctrl+C to stop.\n");
    const spot_status status = spot::platform::ServePrivilegedIndex(g_stop);
    SetConsoleCtrlHandler(ConsoleControl, FALSE);
    spot::platform::ShutdownLogging();
    if (status != SPOT_OK) {
        std::wprintf(L"Index service stopped with error: %hs\n", spot_status_name(status));
        return 1;
    }
    return 0;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc > 1) {
        const std::wstring_view argument = argv[1];
        if (argument == L"--console") {
            return ConsoleMode();
        }
        if (argument == L"--install") {
            return InstallService();
        }
        if (argument == L"--uninstall") {
            return UninstallService();
        }
        if (argument == L"--status") {
            return ServiceStatus();
        }
        if (argument == L"--help" || argument == L"-h" || argument == L"/?") {
            PrintUsage();
            return 0;
        }
        PrintUsage();
        return 1;
    }
    SERVICE_TABLE_ENTRYW table[] = {
        {const_cast<LPWSTR>(spot::platform::kPrivilegedIndexServiceName), ServiceMain},
        {nullptr, nullptr},
    };
    if (StartServiceCtrlDispatcherW(table) == FALSE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) {
            PrintUsage();
            return 1;
        }
        PrintWindowsError(L"StartServiceCtrlDispatcherW", error);
        return 1;
    }
    return 0;
}
