#include "spot/platform/http_client.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include "spot/common/log.h"
#include "spot/platform/utf.h"

namespace spot::platform {
namespace {

constexpr std::size_t kMaxResponseBytes = 16u * 1024u * 1024u;
constexpr auto kPollInterval = std::chrono::milliseconds{25};
constexpr auto kAbortGrace = std::chrono::seconds{2};

bool IsLoopbackHost(std::wstring_view host) noexcept {
    return host == L"127.0.0.1" || host == L"::1" || host == L"[::1]" || host == L"localhost";
}

bool IsSafeHeaderValue(std::string_view text) noexcept {
    return text.find_first_of("\r\n") == std::string_view::npos;
}

DWORD TimeoutMs(std::chrono::milliseconds timeout) noexcept {
    const long long requested = timeout.count();
    const long long clamped = std::clamp<long long>(requested, 100, 10LL * 60 * 1000);
    return static_cast<DWORD>(clamped);
}

/*
 * 会话句柄由两个线程共享：worker 负责创建与最终关闭，等待线程在取消或超时时关闭它，
 * 让阻塞中的同步请求以 ERROR_WINHTTP_OPERATION_CANCELLED 失败。句柄只经由 mutex 交换，
 * 保证恰好关闭一次。
 */
struct Shared {
    std::mutex mutex;
    std::condition_variable done;
    HINTERNET session = nullptr;
    bool finished = false;
    bool aborted = false;
};

struct Job {
    HttpRequest request;
    Shared shared;
    HttpResponse result;
};

HttpResponse Execute(const HttpRequest& request, Shared& shared) {
    HttpResponse response;

    const std::wstring url = FromUtf8(request.url);
    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    wchar_t extra[2048]{};
    components.lpszHostName = host;
    components.dwHostNameLength = static_cast<DWORD>(std::size(host));
    components.lpszUrlPath = path;
    components.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    components.lpszExtraInfo = extra;
    components.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
    if (url.empty() || WinHttpCrackUrl(url.c_str(), 0, 0, &components) == FALSE) {
        response.status = SPOT_ERR_INVALID_ARGUMENT;
        return response;
    }

    std::wstring target = path;
    target += extra;

    const DWORD access = IsLoopbackHost(host) ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    HINTERNET session = WinHttpOpen(L"SpotSearching/1.0", access, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        response.status = SPOT_ERR_IO;
        return response;
    }
    {
        const std::lock_guard lock(shared.mutex);
        if (shared.aborted) {
            WinHttpCloseHandle(session);
            response.status = SPOT_ERR_CANCELLED;
            return response;
        }
        shared.session = session;
    }

    const DWORD timeout = TimeoutMs(request.timeout);
    WinHttpSetTimeouts(session, timeout, timeout, timeout, timeout);

    HINTERNET connection = WinHttpConnect(session, host, components.nPort, 0);
    HINTERNET handle = nullptr;
    if (connection != nullptr) {
        const DWORD flags = components.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
        const std::wstring method = FromUtf8(request.method);
        handle = WinHttpOpenRequest(connection, method.c_str(), target.c_str(), nullptr, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    }

    std::wstring headers;
    for (const auto& [name, value] : request.headers) {
        headers += FromUtf8(name);
        headers += L": ";
        headers += FromUtf8(value);
        headers += L"\r\n";
    }

    bool ready = false;
    if (handle == nullptr) {
        response.status = SPOT_ERR_IO;
    } else {
        void* body = request.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(request.body.data());
        const DWORD body_size = static_cast<DWORD>(request.body.size());
        const BOOL sent = WinHttpSendRequest(handle, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                                             static_cast<DWORD>(headers.size()), body, body_size, body_size, 0);
        if (sent == FALSE || WinHttpReceiveResponse(handle, nullptr) == FALSE) {
            response.status = SPOT_ERR_IO;
        } else {
            ready = true;
        }
    }

    HANDLE download_file = INVALID_HANDLE_VALUE;
    if (ready) {
        DWORD status_code = 0;
        DWORD status_size = sizeof(status_code);
        const BOOL queried =
            WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_size, WINHTTP_NO_HEADER_INDEX);
        if (queried == FALSE) {
            response.status = SPOT_ERR_IO;
        } else {
            response.http_status = static_cast<int>(status_code);
            response.status = SPOT_OK;
            if (!request.download_path.empty()) {
                std::error_code error;
                if (!request.download_path.parent_path().empty()) {
                    std::filesystem::create_directories(request.download_path.parent_path(), error);
                }
                if (error) {
                    response.status = SPOT_ERR_IO;
                } else {
                    download_file =
                        CreateFileW(request.download_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                    nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (download_file == INVALID_HANDLE_VALUE) {
                        response.status = SPOT_ERR_IO;
                    }
                }
            }
            std::uint64_t total = 0;
            while (response.status == SPOT_OK) {
                DWORD available = 0;
                if (WinHttpQueryDataAvailable(handle, &available) == FALSE) {
                    response.status = SPOT_ERR_IO;
                    break;
                }
                if (available == 0) {
                    break;
                }
                std::string chunk(available, '\0');
                DWORD read = 0;
                if (WinHttpReadData(handle, chunk.data(), available, &read) == FALSE) {
                    response.status = SPOT_ERR_IO;
                    break;
                }
                if (download_file != INVALID_HANDLE_VALUE) {
                    if (request.max_download_bytes != 0 && total + read > request.max_download_bytes) {
                        response.status = SPOT_ERR_BUFFER_TOO_SMALL;
                        break;
                    }
                    DWORD written = 0;
                    if (WriteFile(download_file, chunk.data(), read, &written, nullptr) == FALSE || written != read) {
                        response.status = SPOT_ERR_IO;
                        break;
                    }
                    total += read;
                    continue;
                }
                if (response.body.size() + read > kMaxResponseBytes) {
                    response.body.clear();
                    response.status = SPOT_ERR_BUFFER_TOO_SMALL;
                    break;
                }
                response.body.append(chunk.data(), read);
            }
        }
    }

    if (download_file != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(download_file);
        CloseHandle(download_file);
        if (response.status != SPOT_OK) {
            std::error_code error;
            std::filesystem::remove(request.download_path, error);
        }
    }

    if (handle != nullptr) {
        WinHttpCloseHandle(handle);
    }
    if (connection != nullptr) {
        WinHttpCloseHandle(connection);
    }

    HINTERNET owned = nullptr;
    bool aborted = false;
    {
        const std::lock_guard lock(shared.mutex);
        owned = std::exchange(shared.session, nullptr);
        aborted = shared.aborted;
    }
    if (owned != nullptr) {
        WinHttpCloseHandle(owned);
    }

    if (response.status != SPOT_OK) {
        response.body.clear();
        if (aborted) {
            response.status = SPOT_ERR_CANCELLED;
        }
    }
    return response;
}

class WinHttpClient final : public HttpClient {
  public:
    HttpResponse Send(const HttpRequest& request, const interop::CancelSource* cancel) override {
        HttpResponse invalid;
        invalid.status = SPOT_ERR_INVALID_ARGUMENT;
        if (request.url.empty() || request.method.empty()) {
            return invalid;
        }
        for (const auto& [name, value] : request.headers) {
            if (!IsSafeHeaderValue(name) || !IsSafeHeaderValue(value)) {
                return invalid;
            }
        }

        HttpResponse early;
        if (cancel != nullptr && cancel->cancelled()) {
            early.status = SPOT_ERR_CANCELLED;
            return early;
        }

        auto job = std::make_shared<Job>();
        job->request = request;

        std::thread worker;
        try {
            worker = std::thread([job] {
                try {
                    job->result = Execute(job->request, job->shared);
                } catch (const std::exception&) {
                    job->result = HttpResponse{};
                    job->result.status = SPOT_ERR_INTERNAL;
                } catch (...) {
                    job->result = HttpResponse{};
                    job->result.status = SPOT_ERR_INTERNAL;
                }
                const std::lock_guard lock(job->shared.mutex);
                job->shared.finished = true;
                job->shared.done.notify_all();
            });
        } catch (const std::exception&) {
            HttpResponse failed;
            failed.status = SPOT_ERR_INTERNAL;
            return failed;
        }

        bool cancelled = false;
        bool timed_out = false;
        bool finished = false;
        {
            const auto deadline = std::chrono::steady_clock::now() + std::max(request.timeout, kPollInterval);
            std::optional<std::chrono::steady_clock::time_point> abort_deadline;
            std::unique_lock lock(job->shared.mutex);
            while (!job->shared.finished) {
                const auto now = std::chrono::steady_clock::now();
                if (!abort_deadline.has_value()) {
                    const bool cancel_now = cancel != nullptr && cancel->cancelled();
                    const bool timeout_now = now >= deadline;
                    if (cancel_now || timeout_now) {
                        job->shared.aborted = true;
                        cancelled = cancel_now;
                        timed_out = !cancel_now;
                        if (HINTERNET session = std::exchange(job->shared.session, nullptr)) {
                            WinHttpCloseHandle(session);
                        }
                        abort_deadline = now + kAbortGrace;
                    }
                } else if (now >= *abort_deadline) {
                    break;
                }
                job->shared.done.wait_for(lock, kPollInterval);
            }
            finished = job->shared.finished;
        }

        if (finished) {
            worker.join();
        } else {
            /* 句柄关闭后仍未返回：放弃等待，状态随 job 一起存活到 worker 自行结束。 */
            SPOT_LOG_WARN("http request did not unwind after abort, detaching worker");
            worker.detach();
        }

        if (finished && job->result.status == SPOT_OK) {
            return job->result;
        }
        HttpResponse response;
        if (cancelled) {
            response.status = SPOT_ERR_CANCELLED;
        } else if (timed_out || !finished) {
            response.status = SPOT_ERR_IO;
        } else {
            response = job->result;
        }
        return response;
    }
};

} // namespace

std::unique_ptr<HttpClient> MakeWinHttpClient() {
    return std::make_unique<WinHttpClient>();
}

} // namespace spot::platform
