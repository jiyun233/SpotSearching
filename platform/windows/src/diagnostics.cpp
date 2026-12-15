#include "spot/platform/diagnostics.h"

#include <windows.h>
#include <dbghelp.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/log.h"
#include "spot/platform/utf.h"

namespace spot::platform {
namespace {

std::filesystem::path g_crash_dir;
std::string g_version;

std::wstring TimestampText() {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t text[32]{};
    swprintf_s(text, L"%04u%02u%02u-%02u%02u%02u", static_cast<unsigned>(now.wYear), static_cast<unsigned>(now.wMonth),
               static_cast<unsigned>(now.wDay), static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute),
               static_cast<unsigned>(now.wSecond));
    return text;
}

std::string Narrow(std::wstring_view text) {
    return ToUtf8(text);
}

void WriteTextFile(const std::filesystem::path& path, std::string_view text) {
    const HANDLE file =
        CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    FlushFileBuffers(file);
    CloseHandle(file);
}

/* 崩溃路径上不能抛异常：dump 失败也要安静返回，让进程继续按默认方式终止。 */
void WriteCrashDump(EXCEPTION_POINTERS* info, const char* reason) {
    if (g_crash_dir.empty()) {
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(g_crash_dir, error);

    const std::wstring base = L"crash-" + TimestampText() + L"-" + std::to_wstring(GetCurrentProcessId());
    const std::filesystem::path dump_path = g_crash_dir / (base + L".dmp");
    const std::filesystem::path summary_path = g_crash_dir / (base + L".txt");

    const HANDLE file =
        CreateFileW(dump_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION exception{};
        exception.ThreadId = GetCurrentThreadId();
        exception.ExceptionPointers = info;
        exception.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal,
                          info != nullptr ? &exception : nullptr, nullptr, nullptr);
        CloseHandle(file);
    }

    char summary[1024]{};
    unsigned long code = 0;
    void* address = nullptr;
    if (info != nullptr && info->ExceptionRecord != nullptr) {
        code = static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode);
        address = info->ExceptionRecord->ExceptionAddress;
    }
    std::snprintf(summary, sizeof(summary),
                  "SpotSearching crash report\nversion=%s\nreason=%s\nexception=0x%08lx\naddress=%p\npid=%lu\n",
                  g_version.c_str(), reason, code, address, static_cast<unsigned long>(GetCurrentProcessId()));
    WriteTextFile(summary_path, summary);

    /* 只报告路径，避免在崩溃上下文里再做更多格式化。 */
    OutputDebugStringW((L"SpotSearching crash dump: " + dump_path.native() + L"\n").c_str());
}

void OnTerminate() {
    WriteCrashDump(nullptr, "std::terminate");
    std::_Exit(3);
}

LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* info) {
    WriteCrashDump(info, "unhandled exception");
    return EXCEPTION_EXECUTE_HANDLER;
}

std::string ReadRegistryString(HKEY root, const wchar_t* subkey, const wchar_t* name) {
    wchar_t buffer[256]{};
    DWORD bytes = sizeof(buffer) - sizeof(wchar_t);
    if (RegGetValueW(root, subkey, name, RRF_RT_REG_SZ, nullptr, buffer, &bytes) != ERROR_SUCCESS) {
        return {};
    }
    return ToUtf8(buffer);
}

void CopyIfRegularFile(const std::filesystem::path& source, const std::filesystem::path& target) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(source, error)) {
        return;
    }
    std::filesystem::copy_file(source, target, std::filesystem::copy_options::overwrite_existing, error);
}

std::filesystem::path ModulePath() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    return buffer;
}

/* 用系统自带 bsdtar 打 zip；失败时保留文件夹，调用方仍可用。 */
bool CreateZip(const std::filesystem::path& zip_path, const std::filesystem::path& directory) {
    wchar_t system_dir[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(system_dir, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return false;
    }
    const std::filesystem::path tar = std::filesystem::path{system_dir} / L"tar.exe";
    if (!std::filesystem::exists(tar)) {
        return false;
    }

    std::wstring command = L'"' + tar.native() + L"\" --format=zip -cf \"" + zip_path.native() + L"\" -C \"" +
                           directory.native() + L"\" .";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                       &process) == FALSE) {
        return false;
    }
    CloseHandle(process.hThread);
    const DWORD wait = WaitForSingleObject(process.hProcess, 60000);
    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hProcess);
    return wait == WAIT_OBJECT_0 && exit_code == 0 && std::filesystem::exists(zip_path);
}

} // namespace

void InstallCrashHandler(const AppPaths& paths, std::string_view version) {
    g_crash_dir = paths.crash_dir;
    g_version.assign(version);
    std::error_code error;
    std::filesystem::create_directories(g_crash_dir, error);
    SetUnhandledExceptionFilter(&OnUnhandledException);
    std::set_terminate(&OnTerminate);
}

DiagnosticsBundle CreateDiagnosticsBundle(const AppPaths& paths, std::string_view version) {
    DiagnosticsBundle result;
    const std::wstring stamp = TimestampText();
    const std::filesystem::path staging = paths.DiagnosticsDir() / (L"SpotSearching-Diagnostics-" + stamp);
    std::error_code error;
    std::filesystem::create_directories(staging, error);
    if (error) {
        result.status = SPOT_ERR_IO;
        return result;
    }

    for (const auto& entry : std::filesystem::directory_iterator(paths.log_dir, error)) {
        if (error) {
            break;
        }
        if (entry.is_regular_file(error) && entry.path().extension() == L".log") {
            CopyIfRegularFile(entry.path(), staging / entry.path().filename());
        }
    }
    for (const auto& entry : std::filesystem::directory_iterator(paths.crash_dir, error)) {
        if (error) {
            break;
        }
        const auto extension = entry.path().extension();
        if (entry.is_regular_file(error) && (extension == L".dmp" || extension == L".txt")) {
            CopyIfRegularFile(entry.path(), staging / entry.path().filename());
        }
    }
    CopyIfRegularFile(paths.ConfigFile(), staging / L"settings.json");

    std::string environment;
    environment += "SpotSearching diagnostics\n";
    environment += "version=" + std::string{version} + "\n";
    environment +=
        "os=" +
        ReadRegistryString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"ProductName") +
        "\n";
    environment += "build=" +
                   ReadRegistryString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                                      L"CurrentBuildNumber") +
                   "\n";
    environment +=
        "display_version=" +
        ReadRegistryString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion") +
        "\n";
    environment += "install_path=" + Narrow(ModulePath().native()) + "\n";
    environment += "log_dir=" + Narrow(paths.log_dir.native()) + "\n";
    environment += "data_dir=" + Narrow(paths.data_dir.native()) + "\n";
    wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
    if (GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH) > 0) {
        environment += "locale=" + ToUtf8(locale) + "\n";
    }
    environment += "collected_at=" + Narrow(stamp) + "\n";
    WriteTextFile(staging / L"environment.txt", environment);

    const std::filesystem::path zip = paths.DiagnosticsDir() / (L"SpotSearching-Diagnostics-" + stamp + L".zip");
    if (CreateZip(zip, staging)) {
        std::filesystem::remove_all(staging, error);
        result.path = zip;
    } else {
        SPOT_LOG_WARN("diagnostics zip unavailable; keeping folder %s", ToUtf8(staging.native()).c_str());
        result.path = staging;
    }
    result.status = SPOT_OK;
    return result;
}

} // namespace spot::platform
