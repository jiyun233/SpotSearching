#include "spot/services/plugin_host.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "spot/common/log.h"
#include "spot/platform/file_catalog.h"
#include "spot/platform/utf.h"
#include "spot/plugin/plugin_api.h"
#include "spot/services/plugin_worker_protocol.h"

namespace spot::services {
namespace {

constexpr std::uint32_t kKnownCapabilities = SPOT_PLUGIN_CAP_SEARCH_SOURCE | SPOT_PLUGIN_CAP_FILE_TYPE |
                                             SPOT_PLUGIN_CAP_COMMAND | SPOT_PLUGIN_CAP_AI_PROVIDER |
                                             SPOT_PLUGIN_CAP_UI_EXTENSION;
constexpr std::uint32_t kHostSupportedCapabilities = SPOT_PLUGIN_CAP_SEARCH_SOURCE;
constexpr std::size_t kMaxTargetBytes = 2048;
constexpr std::size_t kMaxTitleBytes = 512;
constexpr std::size_t kMaxSubtitleBytes = 1024;

constexpr DWORD kHelloTimeoutMs = 10000;
constexpr DWORD kInitTimeoutMs = 10000;
constexpr DWORD kSearchTimeoutMs = 15000;
constexpr DWORD kShutdownTimeoutMs = 3000;
constexpr DWORD kQuitWaitMs = 500;

using plugin_ipc::FrameHeader;
using plugin_ipc::kCmdInit;
using plugin_ipc::kCmdQuit;
using plugin_ipc::kCmdSearch;
using plugin_ipc::kCmdShutdown;
using plugin_ipc::kMaxFramePayload;
using plugin_ipc::kMsgError;
using plugin_ipc::kMsgHello;
using plugin_ipc::kMsgInitResult;
using plugin_ipc::kMsgLog;
using plugin_ipc::kMsgSearchResult;
using plugin_ipc::kMsgShutdownResult;
using plugin_ipc::PayloadReader;
using plugin_ipc::PayloadWriter;

std::string BoundedString(const char* text, std::size_t capacity) {
    if (text == nullptr || capacity == 0) {
        return {};
    }
    std::size_t length = 0;
    while (length < capacity && text[length] != '\0') {
        ++length;
    }
    return std::string(text, length);
}

std::string AsciiLower(std::string_view text) {
    std::string lowered;
    lowered.reserve(text.size());
    for (const char ch : text) {
        lowered.push_back(ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch);
    }
    return lowered;
}

bool ValidPluginId(std::string_view id) {
    if (id.empty() || id.size() >= SPOT_PLUGIN_ID_MAX) {
        return false;
    }
    for (const char ch : id) {
        const bool allowed = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                             ch == '.' || ch == '_' || ch == '-';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

spot_item_kind MapPluginKind(std::uint32_t kind) {
    switch (kind) {
    case SPOT_PLUGIN_KIND_APP:
        return SPOT_ITEM_APP;
    case SPOT_PLUGIN_KIND_FILE:
        return SPOT_ITEM_FILE;
    case SPOT_PLUGIN_KIND_FOLDER:
        return SPOT_ITEM_FOLDER;
    case SPOT_PLUGIN_KIND_COMMAND:
        return SPOT_ITEM_COMMAND;
    case SPOT_PLUGIN_KIND_WEB:
        return SPOT_ITEM_WEB;
    case SPOT_PLUGIN_KIND_AI:
        return SPOT_ITEM_AI;
    default:
        return SPOT_ITEM_UNKNOWN;
    }
}

std::string FileNameOf(std::string_view path) {
    const auto slash = path.find_last_of("\\/");
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

/* ------------------------------------------------------------------ 工作进程管理 */

std::wstring QuoteArgument(const std::wstring& argument) {
    const bool needs_quotes = argument.empty() || argument.find_first_of(L" \t\"") != std::wstring::npos;
    if (!needs_quotes) {
        return argument;
    }
    std::wstring quoted;
    quoted += L'"';
    std::size_t index = 0;
    while (index < argument.size()) {
        std::size_t backslashes = 0;
        while (index < argument.size() && argument[index] == L'\\') {
            ++index;
            ++backslashes;
        }
        if (index == argument.size()) {
            quoted.append(backslashes * 2, L'\\');
            break;
        }
        if (argument[index] == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted += L'"';
        } else {
            quoted.append(backslashes, L'\\');
            quoted += argument[index];
        }
        ++index;
    }
    quoted += L'"';
    return quoted;
}

std::wstring HandleHex(HANDLE handle) {
    wchar_t buffer[32];
    std::swprintf(buffer, sizeof(buffer) / sizeof(buffer[0]), L"%llX",
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(handle)));
    return std::wstring(buffer);
}

std::filesystem::path ExecutableDirectory() {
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
    return std::filesystem::path(buffer).parent_path();
}

/* 解析 spot_plugin_worker.exe：环境变量 SPOT_PLUGIN_WORKER > 主程序同目录 > PATH 搜索。 */
std::filesystem::path ResolveWorkerExecutable() {
    std::error_code error;
    const wchar_t* const env_key = L"SPOT_PLUGIN_WORKER";
    const DWORD needed = GetEnvironmentVariableW(env_key, nullptr, 0);
    if (needed > 0) {
        std::wstring value(needed, L'\0');
        const DWORD written = GetEnvironmentVariableW(env_key, value.data(), needed);
        if (written > 0 && written < needed) {
            value.resize(written);
            const std::filesystem::path candidate(value);
            if (std::filesystem::is_regular_file(candidate, error)) {
                return candidate;
            }
        }
    }
    const std::filesystem::path directory = ExecutableDirectory();
    if (!directory.empty()) {
        const std::filesystem::path beside = directory / L"spot_plugin_worker.exe";
        if (std::filesystem::is_regular_file(beside, error)) {
            return beside;
        }
    }
    wchar_t found[MAX_PATH];
    const DWORD length = SearchPathW(nullptr, L"spot_plugin_worker.exe", nullptr, MAX_PATH, found, nullptr);
    if (length > 0 && length < MAX_PATH) {
        const std::filesystem::path candidate(found);
        if (std::filesystem::is_regular_file(candidate, error)) {
            return candidate;
        }
    }
    return {};
}

class PluginWorker {
  public:
    enum class ReadStatus { kOk, kCancelled, kTimeout, kClosed };

    PluginWorker(HANDLE process, HANDLE in_write, HANDLE out_read) noexcept
        : process_(process), in_write_(in_write), out_read_(out_read) {}

    ~PluginWorker() {
        if (process_ != nullptr && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) {
            TerminateProcess(process_, 1);
            WaitForSingleObject(process_, 1000);
        }
        if (in_write_ != nullptr) {
            CloseHandle(in_write_);
        }
        if (out_read_ != nullptr) {
            CloseHandle(out_read_);
        }
        if (process_ != nullptr) {
            CloseHandle(process_);
        }
    }

    PluginWorker(const PluginWorker&) = delete;
    PluginWorker& operator=(const PluginWorker&) = delete;

    bool Send(std::uint32_t type, const std::vector<std::uint8_t>& payload) {
        if (in_write_ == nullptr || payload.size() > kMaxFramePayload) {
            return false;
        }
        FrameHeader header{type, static_cast<std::uint32_t>(payload.size())};
        if (!WriteAll(&header, sizeof(header))) {
            return false;
        }
        return payload.empty() || WriteAll(payload.data(), payload.size());
    }

    ReadStatus ReadMessage(DWORD timeout_ms, const interop::CancelSource* cancel, std::uint32_t& type,
                           std::vector<std::uint8_t>& payload) {
        const ULONGLONG deadline = GetTickCount64() + timeout_ms;
        FrameHeader header{};
        ReadStatus status = ReadExact(&header, sizeof(header), deadline, cancel);
        if (status != ReadStatus::kOk) {
            return status;
        }
        if (header.size > kMaxFramePayload) {
            Terminate();
            return ReadStatus::kClosed;
        }
        payload.resize(header.size);
        if (header.size != 0) {
            status = ReadExact(payload.data(), header.size, deadline, cancel);
            if (status != ReadStatus::kOk) {
                return status;
            }
        }
        type = header.type;
        return ReadStatus::kOk;
    }

    void Terminate() noexcept {
        if (process_ != nullptr && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) {
            TerminateProcess(process_, 1);
            WaitForSingleObject(process_, 2000);
        }
    }

    bool WaitExit(DWORD timeout_ms) const noexcept {
        return process_ == nullptr || WaitForSingleObject(process_, timeout_ms) == WAIT_OBJECT_0;
    }

    std::uint32_t ExitCode() const noexcept {
        DWORD code = 0;
        if (process_ == nullptr || GetExitCodeProcess(process_, &code) == FALSE) {
            return 0;
        }
        return static_cast<std::uint32_t>(code);
    }

  private:
    bool WriteAll(const void* data, std::size_t size) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        std::size_t offset = 0;
        while (offset < size) {
            DWORD written = 0;
            const std::size_t remaining = size - offset;
            const DWORD chunk = static_cast<DWORD>(remaining > 0x10000u ? 0x10000u : remaining);
            if (WriteFile(in_write_, bytes + offset, chunk, &written, nullptr) == FALSE || written == 0) {
                return false;
            }
            offset += written;
        }
        return true;
    }

    ReadStatus ReadExact(void* data, std::size_t size, ULONGLONG deadline, const interop::CancelSource* cancel) {
        auto* bytes = static_cast<std::uint8_t*>(data);
        std::size_t offset = 0;
        while (offset < size) {
            if (cancel != nullptr && cancel->cancelled()) {
                return ReadStatus::kCancelled;
            }
            DWORD available = 0;
            if (PeekNamedPipe(out_read_, nullptr, 0, nullptr, &available, nullptr) == FALSE) {
                return ReadStatus::kClosed;
            }
            if (available > 0) {
                const std::size_t remaining = size - offset;
                const DWORD chunk = static_cast<DWORD>(available < remaining ? available : remaining);
                DWORD read = 0;
                if (ReadFile(out_read_, bytes + offset, chunk, &read, nullptr) == FALSE || read == 0) {
                    return ReadStatus::kClosed;
                }
                offset += read;
                continue;
            }
            if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
                return ReadStatus::kClosed;
            }
            if (GetTickCount64() >= deadline) {
                return ReadStatus::kTimeout;
            }
            Sleep(1);
        }
        return ReadStatus::kOk;
    }

    HANDLE process_ = nullptr;
    HANDLE in_write_ = nullptr;
    HANDLE out_read_ = nullptr;
};

std::unique_ptr<PluginWorker> SpawnWorker(const std::filesystem::path& worker_executable,
                                          const std::filesystem::path& plugin_path, std::string& error) {
    SECURITY_ATTRIBUTES inheritable{};
    inheritable.nLength = sizeof(inheritable);
    inheritable.bInheritHandle = TRUE;

    HANDLE in_read = nullptr;
    HANDLE in_write = nullptr;
    HANDLE out_read = nullptr;
    HANDLE out_write = nullptr;
    HANDLE nul = INVALID_HANDLE_VALUE;
    std::vector<std::uint8_t> attribute_buffer;
    LPPROC_THREAD_ATTRIBUTE_LIST attributes = nullptr;
    PROCESS_INFORMATION process_info{};
    bool created = false;

    const auto cleanup = [&]() {
        if (attributes != nullptr) {
            DeleteProcThreadAttributeList(attributes);
        }
        if (in_read != nullptr) {
            CloseHandle(in_read);
        }
        if (in_write != nullptr) {
            CloseHandle(in_write);
        }
        if (out_read != nullptr) {
            CloseHandle(out_read);
        }
        if (out_write != nullptr) {
            CloseHandle(out_write);
        }
        if (nul != INVALID_HANDLE_VALUE) {
            CloseHandle(nul);
        }
    };

    if (worker_executable.empty()) {
        error = "worker executable path is empty";
        return nullptr;
    }
    if (CreatePipe(&in_read, &in_write, &inheritable, 0) == FALSE ||
        CreatePipe(&out_read, &out_write, &inheritable, 0) == FALSE) {
        error = "CreatePipe failed";
        cleanup();
        return nullptr;
    }
    nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nul == INVALID_HANDLE_VALUE) {
        error = "CreateFile(NUL) failed";
        cleanup();
        return nullptr;
    }
    SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);

    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    attribute_buffer.resize(attribute_size);
    attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_buffer.data());
    if (InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size) == FALSE) {
        attributes = nullptr;
        error = "InitializeProcThreadAttributeList failed";
        cleanup();
        return nullptr;
    }
    HANDLE inherited[] = {in_read, out_write, nul};
    if (UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited),
                                  nullptr, nullptr) == FALSE) {
        error = "UpdateProcThreadAttribute failed";
        cleanup();
        return nullptr;
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = nul;
    startup.StartupInfo.hStdOutput = nul;
    startup.StartupInfo.hStdError = nul;
    startup.lpAttributeList = attributes;

    std::wstring command_line = QuoteArgument(worker_executable.wstring());
    command_line += L" --in ";
    command_line += HandleHex(in_read);
    command_line += L" --out ";
    command_line += HandleHex(out_write);
    command_line += L' ';
    command_line += QuoteArgument(plugin_path.wstring());

    created = CreateProcessW(worker_executable.c_str(), command_line.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                             nullptr, &startup.StartupInfo, &process_info) != FALSE;
    if (!created) {
        error = "CreateProcessW failed (win32=" + std::to_string(GetLastError()) + ")";
        cleanup();
        return nullptr;
    }
    DeleteProcThreadAttributeList(attributes);
    CloseHandle(in_read);
    CloseHandle(out_write);
    CloseHandle(nul);
    CloseHandle(process_info.hThread);
    return std::make_unique<PluginWorker>(process_info.hProcess, in_write, out_read);
}

struct PluginRecord {
    PluginDescriptor descriptor;
    std::filesystem::path path;
    std::uint32_t granted_capabilities = 0;
    bool enabled = false;
    bool initialized = false;
    bool failed = false;
    bool has_search = false;
    std::unique_ptr<PluginWorker> worker;
};

struct HelloInfo {
    spot_plugin_metadata metadata{};
    std::uint32_t export_struct_size = 0;
    std::uint32_t export_abi_version = 0;
    std::uint32_t has_search = 0;
};

bool ParseHelloSuccess(PayloadReader& reader, HelloInfo& out) {
    return reader.Bytes(&out.metadata, sizeof(out.metadata)) && reader.U32(out.export_struct_size) &&
           reader.U32(out.export_abi_version) && reader.U32(out.has_search) && reader.AtEnd();
}

/* ------------------------------------------------------------------ 宿主实现 */

class PluginHostImpl final : public PluginHost {
  public:
    ~PluginHostImpl() override {
        std::lock_guard lock(mutex_);
        UnloadAllLocked();
    }

    spot_status Scan(std::string_view directory) override {
        std::lock_guard lock(mutex_);
        UnloadAllLocked();
        worker_executable_.clear();

        if (directory.empty()) {
            return SPOT_OK;
        }
        const std::filesystem::path root = platform::FromUtf8(directory);
        std::error_code error;
        if (!std::filesystem::is_directory(root, error)) {
            return SPOT_OK;
        }

        std::vector<std::filesystem::path> candidates;
        for (const auto& entry : std::filesystem::directory_iterator(root, error)) {
            if (error) {
                break;
            }
            if (!entry.is_regular_file(error)) {
                continue;
            }
            const std::wstring extension = entry.path().extension().native();
            if (AsciiLower(platform::ToUtf8(extension)) == ".dll") {
                candidates.push_back(entry.path());
            }
        }
        std::sort(candidates.begin(), candidates.end());
        if (candidates.empty()) {
            return SPOT_OK;
        }

        worker_executable_ = ResolveWorkerExecutable();
        if (worker_executable_.empty()) {
            SPOT_LOG_ERROR(
                "未找到插件宿主工作进程 spot_plugin_worker.exe（需与主程序同目录或设置 SPOT_PLUGIN_WORKER）");
            return SPOT_ERR_IO;
        }
        for (const auto& path : candidates) {
            LoadPluginMetadataLocked(path);
        }
        return SPOT_OK;
    }

    spot_status Enable(std::string_view plugin_id) override {
        std::lock_guard lock(mutex_);
        PluginRecord* record = FindLocked(plugin_id);
        if (record == nullptr) {
            return SPOT_ERR_NOT_FOUND;
        }
        if (record->failed) {
            SPOT_LOG_WARN("插件 %s 之前发生故障，已拒绝再次启用", record->descriptor.id.c_str());
            return SPOT_ERR_IO;
        }
        if (record->enabled) {
            return SPOT_OK;
        }
        const std::uint32_t declared = record->descriptor.capabilities;
        const std::uint32_t granted = declared & kHostSupportedCapabilities;
        if ((granted & SPOT_PLUGIN_CAP_SEARCH_SOURCE) == 0) {
            SPOT_LOG_WARN("插件 %s 未声明 SearchSource 能力（声明能力=0x%X），拒绝启用", record->descriptor.id.c_str(),
                          declared);
            return SPOT_ERR_UNSUPPORTED;
        }

        record->granted_capabilities = granted;
        const spot_status status = StartWorkerLocked(*record, granted);
        if (status != SPOT_OK) {
            record->granted_capabilities = 0;
            return status;
        }
        record->enabled = true;
        record->initialized = true;
        SPOT_LOG_INFO("插件已启用：%s（授予能力=0x%X）", record->descriptor.id.c_str(), granted);
        return SPOT_OK;
    }

    spot_status Disable(std::string_view plugin_id) override {
        std::lock_guard lock(mutex_);
        PluginRecord* record = FindLocked(plugin_id);
        if (record == nullptr) {
            return SPOT_ERR_NOT_FOUND;
        }
        CloseWorkerLocked(*record, true);
        record->enabled = false;
        record->initialized = false;
        record->granted_capabilities = 0;
        SPOT_LOG_INFO("插件已禁用：%s", record->descriptor.id.c_str());
        return SPOT_OK;
    }

    std::vector<PluginDescriptor> Discovered() const override {
        std::lock_guard lock(mutex_);
        std::vector<PluginDescriptor> descriptors;
        descriptors.reserve(records_.size());
        for (const auto& record : records_) {
            descriptors.push_back(record->descriptor);
        }
        return descriptors;
    }

    bool IsEnabled(std::string_view plugin_id) const override {
        std::lock_guard lock(mutex_);
        const PluginRecord* record = FindLocked(plugin_id);
        return record != nullptr && record->enabled && !record->failed;
    }

    bool HasEnabledPlugins() const override {
        std::lock_guard lock(mutex_);
        return std::any_of(records_.begin(), records_.end(),
                           [](const auto& record) { return record->enabled && !record->failed; });
    }

    spot_status Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                       std::vector<SearchItem>& out) override {
        out.clear();
        if (query.empty() || limit == 0) {
            return SPOT_OK;
        }
        std::lock_guard lock(mutex_);
        if (cancel.cancelled()) {
            return SPOT_ERR_CANCELLED;
        }
        const std::string query_text(query);
        for (auto& record : records_) {
            if (!record->enabled || record->failed || !record->has_search ||
                (record->granted_capabilities & SPOT_PLUGIN_CAP_SEARCH_SOURCE) == 0) {
                continue;
            }
            if (out.size() >= limit) {
                break;
            }
            if (cancel.cancelled()) {
                out.clear();
                return SPOT_ERR_CANCELLED;
            }
            if (!record->worker) {
                const spot_status restart = StartWorkerLocked(*record, record->granted_capabilities);
                if (restart != SPOT_OK) {
                    record->enabled = false;
                    record->initialized = false;
                    record->granted_capabilities = 0;
                    continue;
                }
                record->initialized = true;
            }
            const std::size_t remaining = limit - out.size();
            PayloadWriter request;
            request.Str(query_text);
            request.U32(static_cast<std::uint32_t>(remaining));
            if (!record->worker->Send(kCmdSearch, request.Data())) {
                HandleWorkerFailureLocked(*record, PluginWorker::ReadStatus::kClosed, "搜索");
                continue;
            }
            std::vector<std::uint8_t> response;
            PluginWorker::ReadStatus read_status = PluginWorker::ReadStatus::kClosed;
            if (!WaitForResponseLocked(*record, kMsgSearchResult, kSearchTimeoutMs, &cancel, response, read_status)) {
                if (read_status == PluginWorker::ReadStatus::kCancelled) {
                    record->worker->Terminate();
                    record->worker.reset();
                    record->initialized = false;
                    out.clear();
                    return SPOT_ERR_CANCELLED;
                }
                HandleWorkerFailureLocked(*record, read_status, "搜索");
                continue;
            }
            if (cancel.cancelled()) {
                out.clear();
                return SPOT_ERR_CANCELLED;
            }

            PayloadReader reader(response.data(), response.size());
            std::int32_t result_code = 0;
            std::uint32_t count = 0;
            if (!reader.I32(result_code) || !reader.U32(count)) {
                HandleWorkerFailureLocked(*record, PluginWorker::ReadStatus::kClosed, "搜索");
                continue;
            }
            if (result_code != 0) {
                SPOT_LOG_WARN("插件 %s 搜索返回错误 %d，丢弃本批结果", record->descriptor.id.c_str(), result_code);
                continue;
            }
            std::vector<SearchItem> produced;
            produced.reserve(std::min<std::size_t>(count, remaining));
            bool valid = true;
            for (std::uint32_t index = 0; index < count; ++index) {
                std::uint32_t score = 0;
                std::uint32_t kind = 0;
                std::string title;
                std::string subtitle;
                std::string target;
                if (!reader.U32(score) || !reader.U32(kind) || !reader.Str(title) || !reader.Str(subtitle) ||
                    !reader.Str(target)) {
                    valid = false;
                    break;
                }
                SearchItem item;
                if (!BuildSearchItem(score, kind, std::move(title), std::move(subtitle), std::move(target), item)) {
                    continue;
                }
                if (produced.size() < remaining) {
                    produced.push_back(std::move(item));
                }
            }
            if (!valid || !reader.AtEnd()) {
                HandleWorkerFailureLocked(*record, PluginWorker::ReadStatus::kClosed, "搜索");
                continue;
            }
            for (SearchItem& item : produced) {
                if (out.size() >= limit) {
                    break;
                }
                out.push_back(std::move(item));
            }
        }
        return SPOT_OK;
    }

  private:
    static bool BuildSearchItem(std::uint32_t score, std::uint32_t kind, std::string title, std::string subtitle,
                                std::string target, SearchItem& item) {
        if (target.empty()) {
            return false;
        }
        item.target = std::move(target);
        item.id = platform::StablePathId(item.target);
        if (item.id == 0) {
            item.id = 1;
        }
        item.kind = MapPluginKind(kind);
        item.source = SPOT_SOURCE_PLUGIN;
        item.match = SPOT_MATCH_NONE;
        item.score = std::min<std::uint32_t>(score, 1000u);
        item.title = title.empty() ? FileNameOf(item.target) : std::move(title);
        item.subtitle = std::move(subtitle);
        return true;
    }

    void LogWorkerMessageLocked(const PluginRecord& record, const std::vector<std::uint8_t>& payload) const {
        PayloadReader reader(payload.data(), payload.size());
        std::uint32_t level = 0;
        std::string text;
        if (!reader.U32(level) || !reader.Str(text)) {
            SPOT_LOG_WARN("plugin %s: 收到无效日志帧", record.descriptor.id.c_str());
            return;
        }
        if (level >= SPOT_PLUGIN_LOG_ERROR) {
            SPOT_LOG_ERROR("plugin %s: %s", record.descriptor.id.c_str(), text.c_str());
        } else if (level == SPOT_PLUGIN_LOG_WARN) {
            SPOT_LOG_WARN("plugin %s: %s", record.descriptor.id.c_str(), text.c_str());
        } else {
            SPOT_LOG_INFO("plugin %s: %s", record.descriptor.id.c_str(), text.c_str());
        }
    }

    bool WaitForResponseLocked(PluginRecord& record, std::uint32_t expected_type, DWORD timeout_ms,
                               const interop::CancelSource* cancel, std::vector<std::uint8_t>& response,
                               PluginWorker::ReadStatus& status) {
        if (!record.worker) {
            status = PluginWorker::ReadStatus::kClosed;
            return false;
        }
        for (;;) {
            std::uint32_t message_type = 0;
            std::vector<std::uint8_t> payload;
            status = record.worker->ReadMessage(timeout_ms, cancel, message_type, payload);
            if (status != PluginWorker::ReadStatus::kOk) {
                return false;
            }
            if (message_type == kMsgLog) {
                LogWorkerMessageLocked(record, payload);
                continue;
            }
            if (message_type == kMsgError) {
                PayloadReader reader(payload.data(), payload.size());
                std::string detail;
                if (reader.Str(detail)) {
                    SPOT_LOG_ERROR("插件 %s 工作进程协议错误：%s", record.descriptor.id.c_str(), detail.c_str());
                } else {
                    SPOT_LOG_ERROR("插件 %s 工作进程协议错误", record.descriptor.id.c_str());
                }
                status = PluginWorker::ReadStatus::kClosed;
                return false;
            }
            if (message_type != expected_type) {
                SPOT_LOG_ERROR("插件 %s 工作进程返回了非预期消息（type=%u）", record.descriptor.id.c_str(),
                               message_type);
                status = PluginWorker::ReadStatus::kClosed;
                return false;
            }
            response = std::move(payload);
            status = PluginWorker::ReadStatus::kOk;
            return true;
        }
    }

    void HandleWorkerFailureLocked(PluginRecord& record, PluginWorker::ReadStatus status, const char* phase) {
        if (record.worker) {
            if (status == PluginWorker::ReadStatus::kTimeout) {
                record.worker->Terminate();
            } else if (!record.worker->WaitExit(200)) {
                record.worker->Terminate();
            }
            const std::uint32_t exit_code = record.worker->ExitCode();
            record.worker.reset();
            if (status == PluginWorker::ReadStatus::kTimeout) {
                SPOT_LOG_ERROR("插件 %s 在%s时超时无响应，已终止并禁用（退出码 0x%08X）", record.descriptor.id.c_str(),
                               phase, exit_code);
            } else {
                SPOT_LOG_ERROR("插件 %s 在%s时进程崩溃或异常退出（退出码 0x%08X），已隔离并禁用",
                               record.descriptor.id.c_str(), phase, exit_code);
            }
        }
        record.failed = true;
        record.enabled = false;
        record.initialized = false;
        record.granted_capabilities = 0;
    }

    void CloseWorkerLocked(PluginRecord& record, bool graceful) {
        if (!record.worker) {
            return;
        }
        if (graceful && record.initialized && !record.failed) {
            PayloadWriter empty;
            bool shutdown_ok = record.worker->Send(kCmdShutdown, empty.Data());
            if (shutdown_ok) {
                std::vector<std::uint8_t> response;
                PluginWorker::ReadStatus status = PluginWorker::ReadStatus::kClosed;
                shutdown_ok =
                    WaitForResponseLocked(record, kMsgShutdownResult, kShutdownTimeoutMs, nullptr, response, status);
                if (!shutdown_ok) {
                    if (!record.worker->WaitExit(200)) {
                        record.worker->Terminate();
                    }
                    const std::uint32_t exit_code = record.worker->ExitCode();
                    record.worker.reset();
                    record.failed = true;
                    SPOT_LOG_ERROR("插件 %s 关闭时崩溃或超时（退出码 0x%08X），已隔离", record.descriptor.id.c_str(),
                                   exit_code);
                }
            }
        }
        if (record.worker) {
            PayloadWriter empty;
            record.worker->Send(kCmdQuit, empty.Data());
            if (!record.worker->WaitExit(kQuitWaitMs)) {
                record.worker->Terminate();
            }
            record.worker.reset();
        }
        record.initialized = false;
    }

    spot_status StartWorkerLocked(PluginRecord& record, std::uint32_t granted) {
        if (worker_executable_.empty()) {
            worker_executable_ = ResolveWorkerExecutable();
        }
        if (worker_executable_.empty()) {
            SPOT_LOG_ERROR("未找到插件宿主工作进程 spot_plugin_worker.exe（%s）", record.descriptor.id.c_str());
            return SPOT_ERR_IO;
        }
        std::error_code error;
        const std::filesystem::path absolute = std::filesystem::absolute(record.path, error);
        const std::filesystem::path plugin_path = error ? record.path : absolute;
        std::string spawn_error;
        std::unique_ptr<PluginWorker> worker = SpawnWorker(worker_executable_, plugin_path, spawn_error);
        if (!worker) {
            SPOT_LOG_ERROR("插件工作进程启动失败（%s）：%s", record.descriptor.id.c_str(), spawn_error.c_str());
            return SPOT_ERR_IO;
        }
        record.worker = std::move(worker);

        std::uint32_t message_type = 0;
        std::vector<std::uint8_t> payload;
        PluginWorker::ReadStatus status = record.worker->ReadMessage(kHelloTimeoutMs, nullptr, message_type, payload);
        if (status != PluginWorker::ReadStatus::kOk || message_type != kMsgHello) {
            HandleWorkerFailureLocked(
                record, status == PluginWorker::ReadStatus::kOk ? PluginWorker::ReadStatus::kClosed : status,
                "加载/读取元数据");
            return SPOT_ERR_INTERNAL;
        }
        PayloadReader hello_reader(payload.data(), payload.size());
        std::int32_t hello_status = 1;
        std::string detail;
        if (!hello_reader.I32(hello_status) || !hello_reader.Str(detail)) {
            SPOT_LOG_ERROR("插件 %s 工作进程 hello 帧格式错误", record.descriptor.id.c_str());
            CloseWorkerLocked(record, false);
            return SPOT_ERR_IO;
        }
        if (hello_status != 0) {
            SPOT_LOG_WARN("插件 %s 被拒绝：%s", record.descriptor.id.c_str(), detail.c_str());
            CloseWorkerLocked(record, false);
            return SPOT_ERR_IO;
        }
        HelloInfo hello;
        if (!ParseHelloSuccess(hello_reader, hello) ||
            AsciiLower(BoundedString(hello.metadata.id, sizeof(hello.metadata.id))) !=
                AsciiLower(record.descriptor.id)) {
            SPOT_LOG_ERROR("插件 %s 工作进程返回的元数据与扫描结果不一致", record.descriptor.id.c_str());
            CloseWorkerLocked(record, false);
            return SPOT_ERR_IO;
        }

        PayloadWriter init_request;
        init_request.U32(granted);
        if (!record.worker->Send(kCmdInit, init_request.Data())) {
            HandleWorkerFailureLocked(record, PluginWorker::ReadStatus::kClosed, "初始化");
            return SPOT_ERR_INTERNAL;
        }
        std::vector<std::uint8_t> init_response;
        PluginWorker::ReadStatus init_status = PluginWorker::ReadStatus::kClosed;
        if (!WaitForResponseLocked(record, kMsgInitResult, kInitTimeoutMs, nullptr, init_response, init_status)) {
            HandleWorkerFailureLocked(record, init_status, "初始化");
            return SPOT_ERR_INTERNAL;
        }
        PayloadReader init_reader(init_response.data(), init_response.size());
        std::int32_t result = -1;
        if (!init_reader.I32(result) || !init_reader.AtEnd()) {
            HandleWorkerFailureLocked(record, PluginWorker::ReadStatus::kClosed, "初始化");
            return SPOT_ERR_INTERNAL;
        }
        if (result != 0) {
            SPOT_LOG_WARN("插件 %s 初始化失败（返回 %d），未启用", record.descriptor.id.c_str(), result);
            CloseWorkerLocked(record, false);
            return SPOT_ERR_IO;
        }
        return SPOT_OK;
    }

    void LoadPluginMetadataLocked(const std::filesystem::path& path) {
        const std::string utf8_path = platform::ToUtf8(path.native());
        std::error_code error;
        const std::filesystem::path absolute = std::filesystem::absolute(path, error);
        const std::filesystem::path plugin_path = error ? path : absolute;
        std::string spawn_error;
        std::unique_ptr<PluginWorker> worker = SpawnWorker(worker_executable_, plugin_path, spawn_error);
        if (!worker) {
            SPOT_LOG_WARN("插件工作进程启动失败（%s）：%s", utf8_path.c_str(), spawn_error.c_str());
            return;
        }

        std::uint32_t message_type = 0;
        std::vector<std::uint8_t> payload;
        PluginWorker::ReadStatus status = worker->ReadMessage(kHelloTimeoutMs, nullptr, message_type, payload);
        if (status != PluginWorker::ReadStatus::kOk || message_type != kMsgHello) {
            const bool timed_out = status == PluginWorker::ReadStatus::kTimeout;
            if (!timed_out) {
                worker->WaitExit(1000);
            }
            worker->Terminate();
            const std::uint32_t exit_code = worker->ExitCode();
            worker.reset();
            if (timed_out) {
                SPOT_LOG_ERROR("插件加载/读取元数据超时（%s），已拒绝加载", utf8_path.c_str());
            } else {
                SPOT_LOG_ERROR("插件加载/读取元数据时进程崩溃（退出码 0x%08X，%s），已隔离并拒绝加载", exit_code,
                               utf8_path.c_str());
            }
            return;
        }

        PayloadReader reader(payload.data(), payload.size());
        std::int32_t hello_status = 1;
        std::string detail;
        if (!reader.I32(hello_status) || !reader.Str(detail)) {
            SPOT_LOG_WARN("插件 hello 帧格式错误（%s），已拒绝加载", utf8_path.c_str());
            worker->Send(kCmdQuit, std::vector<std::uint8_t>{});
            worker->WaitExit(kQuitWaitMs);
            return;
        }
        if (hello_status != 0) {
            SPOT_LOG_WARN("插件被拒绝（%s）：%s", utf8_path.c_str(), detail.c_str());
            worker.reset();
            return;
        }
        HelloInfo hello;
        if (!ParseHelloSuccess(reader, hello)) {
            SPOT_LOG_WARN("插件元数据帧格式错误（%s），已拒绝加载", utf8_path.c_str());
            worker->Send(kCmdQuit, std::vector<std::uint8_t>{});
            worker->WaitExit(kQuitWaitMs);
            return;
        }
        const spot_plugin_metadata metadata = hello.metadata;
        worker->Send(kCmdQuit, std::vector<std::uint8_t>{});
        worker->WaitExit(kQuitWaitMs);
        worker.reset();

        if (hello.export_struct_size < sizeof(spot_plugin_export)) {
            SPOT_LOG_WARN("插件导出表过短（%s），已拒绝加载", utf8_path.c_str());
            return;
        }
        if (hello.export_abi_version != kPluginAbiVersion) {
            SPOT_LOG_WARN("插件 ABI 版本不匹配（%s）：导出表=%u，宿主=%u，已拒绝加载", utf8_path.c_str(),
                          hello.export_abi_version, kPluginAbiVersion);
            return;
        }
        if (metadata.abi_version != kPluginAbiVersion) {
            SPOT_LOG_WARN("插件 ABI 版本不匹配（%s）：插件=%u，宿主=%u，已拒绝加载", utf8_path.c_str(),
                          metadata.abi_version, kPluginAbiVersion);
            return;
        }

        const std::string id = BoundedString(metadata.id, sizeof(metadata.id));
        const std::string display_name = BoundedString(metadata.name, sizeof(metadata.name));
        const std::string version = BoundedString(metadata.version, sizeof(metadata.version));
        if (!ValidPluginId(id) || display_name.empty() || version.empty()) {
            SPOT_LOG_WARN("插件元数据字段非法（%s），已拒绝加载", utf8_path.c_str());
            return;
        }
        if ((metadata.capabilities & ~kKnownCapabilities) != 0) {
            SPOT_LOG_WARN("插件 %s 声明了未知能力位 0x%X，已拒绝加载", id.c_str(), metadata.capabilities);
            return;
        }
        if ((metadata.capabilities & SPOT_PLUGIN_CAP_SEARCH_SOURCE) != 0 && hello.has_search == 0) {
            SPOT_LOG_WARN("插件 %s 声明 SearchSource 但未导出 search，已拒绝加载", id.c_str());
            return;
        }
        if (FindLocked(id) != nullptr) {
            SPOT_LOG_WARN("插件 id 重复（%s，%s），已跳过", id.c_str(), utf8_path.c_str());
            return;
        }

        auto record = std::make_unique<PluginRecord>();
        record->descriptor = PluginDescriptor{.id = id,
                                              .display_name = display_name,
                                              .version = version,
                                              .abi_version = metadata.abi_version,
                                              .capabilities = metadata.capabilities};
        record->path = path;
        record->has_search = hello.has_search != 0;
        SPOT_LOG_INFO("发现插件：%s（%s v%s，能力=0x%X）", id.c_str(), display_name.c_str(), version.c_str(),
                      metadata.capabilities);
        records_.push_back(std::move(record));
    }

    void UnloadAllLocked() {
        for (auto& record : records_) {
            if (record->worker) {
                CloseWorkerLocked(*record, record->initialized && !record->failed);
            }
        }
        records_.clear();
    }

    PluginRecord* FindLocked(std::string_view plugin_id) const {
        const std::string lowered = AsciiLower(plugin_id);
        for (const auto& record : records_) {
            if (AsciiLower(record->descriptor.id) == lowered) {
                return record.get();
            }
        }
        return nullptr;
    }

    mutable std::mutex mutex_;
    std::filesystem::path worker_executable_;
    std::vector<std::unique_ptr<PluginRecord>> records_;
};

} // namespace

std::unique_ptr<PluginHost> CreatePluginHost() {
    return std::make_unique<PluginHostImpl>();
}

} // namespace spot::services
