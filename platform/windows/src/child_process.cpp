#include "spot/platform/child_process.h"

#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "spot/common/log.h"
#include "spot/platform/utf.h"

namespace spot::platform {
namespace {

/* MSVC 命令行转义规则：引号前的反斜杠需要翻倍，结尾的反斜杠在引号前同样翻倍。 */
void AppendQuoted(std::wstring& out, std::wstring_view argument) {
    const bool needs_quotes = argument.empty() || argument.find_first_of(L" \t\"") != std::wstring_view::npos;
    if (!needs_quotes) {
        out += argument;
        return;
    }

    out += L'"';
    std::size_t index = 0;
    while (index < argument.size()) {
        std::size_t backslashes = 0;
        while (index < argument.size() && argument[index] == L'\\') {
            ++index;
            ++backslashes;
        }
        if (index == argument.size()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (argument[index] == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out += L'"';
        } else {
            out.append(backslashes, L'\\');
            out += argument[index];
        }
        ++index;
    }
    out += L'"';
}

class Win32ChildProcess final : public ChildProcess {
  public:
    explicit Win32ChildProcess(HANDLE process) noexcept : process_(process) {}

    ~Win32ChildProcess() override {
        Kill();
        if (process_ != nullptr) {
            CloseHandle(process_);
        }
    }

    Win32ChildProcess(const Win32ChildProcess&) = delete;
    Win32ChildProcess& operator=(const Win32ChildProcess&) = delete;

    bool Running() const noexcept override {
        return process_ != nullptr && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT;
    }

    std::uint32_t ExitCode() const noexcept override {
        DWORD code = 0;
        if (process_ == nullptr || GetExitCodeProcess(process_, &code) == FALSE) {
            return 0;
        }
        return static_cast<std::uint32_t>(code);
    }

    void Kill() noexcept override {
        if (process_ != nullptr && Running()) {
            TerminateProcess(process_, 1);
            WaitForSingleObject(process_, 5000);
        }
    }

    bool Wait(std::chrono::milliseconds timeout) override {
        if (process_ == nullptr) {
            return true;
        }
        const auto clamped = std::clamp<long long>(timeout.count(), 0, 60LL * 1000);
        return WaitForSingleObject(process_, static_cast<DWORD>(clamped)) == WAIT_OBJECT_0;
    }

  private:
    HANDLE process_ = nullptr;
};

struct WinsockGuard {
    WinsockGuard() noexcept {
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
    }
    ~WinsockGuard() {
        WSACleanup();
    }
};

} // namespace

std::unique_ptr<ChildProcess> StartChildProcess(const ChildProcessOptions& options, spot_status& status) {
    status = SPOT_ERR_INVALID_ARGUMENT;
    if (options.executable.empty()) {
        return nullptr;
    }

    const std::wstring executable = options.executable.wstring();
    std::wstring command_line;
    AppendQuoted(command_line, executable);
    for (const std::string& argument : options.arguments) {
        command_line += L' ';
        AppendQuoted(command_line, FromUtf8(argument));
    }

    SECURITY_ATTRIBUTES inheritable{};
    inheritable.nLength = sizeof(inheritable);
    inheritable.bInheritHandle = TRUE;

    HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE output = nullptr;
    if (options.log_file.empty()) {
        output = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    } else {
        output = CreateFileW(options.log_file.wstring().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &inheritable, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (input == INVALID_HANDLE_VALUE || output == INVALID_HANDLE_VALUE) {
        if (input != INVALID_HANDLE_VALUE) {
            CloseHandle(input);
        }
        if (output != INVALID_HANDLE_VALUE) {
            CloseHandle(output);
        }
        status = SPOT_ERR_IO;
        return nullptr;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input;
    startup.hStdOutput = output;
    startup.hStdError = output;

    PROCESS_INFORMATION information{};
    const std::wstring working =
        options.working_directory.empty() ? std::wstring{} : options.working_directory.wstring();
    const BOOL created =
        CreateProcessW(executable.c_str(), command_line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                       working.empty() ? nullptr : working.c_str(), &startup, &information);

    CloseHandle(input);
    CloseHandle(output);

    if (created == FALSE) {
        const DWORD error = GetLastError();
        status = (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) ? SPOT_ERR_NOT_FOUND : SPOT_ERR_IO;
        SPOT_LOG_WARN("child process start failed, win32 error=%lu", static_cast<unsigned long>(error));
        return nullptr;
    }

    CloseHandle(information.hThread);
    status = SPOT_OK;
    return std::make_unique<Win32ChildProcess>(information.hProcess);
}

bool StartDetachedProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                          std::string* error) {
    if (executable.empty()) {
        if (error != nullptr) {
            *error = "可执行文件为空";
        }
        return false;
    }

    std::wstring command_line;
    AppendQuoted(command_line, executable.wstring());
    for (const std::string& argument : arguments) {
        command_line += L' ';
        AppendQuoted(command_line, FromUtf8(argument));
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION information{};
    if (CreateProcessW(executable.c_str(), command_line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       nullptr, &startup, &information) == FALSE) {
        if (error != nullptr) {
            *error = "启动进程失败（Win32 " + std::to_string(GetLastError()) + "）";
        }
        return false;
    }
    CloseHandle(information.hThread);
    CloseHandle(information.hProcess);
    return true;
}

std::uint16_t PickFreeLoopbackPort() {
    static const WinsockGuard guard;

    const SOCKET socket_handle = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_handle == INVALID_SOCKET) {
        return 0;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = 0;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    std::uint16_t port = 0;
    if (::bind(socket_handle, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) {
        int length = sizeof(address);
        if (::getsockname(socket_handle, reinterpret_cast<sockaddr*>(&address), &length) == 0) {
            port = ntohs(address.sin_port);
        }
    }
    ::closesocket(socket_handle);
    return port;
}

} // namespace spot::platform
