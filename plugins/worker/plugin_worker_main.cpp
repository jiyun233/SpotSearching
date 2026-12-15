#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "spot/plugin/plugin_api.h"
#include "spot/services/plugin_worker_protocol.h"

/*
 * 独立插件工作进程：每个插件 DLL 由一个本进程加载并执行。
 *
 * 宿主通过命令行传入两个继承句柄（协议管道）与插件 DLL 绝对路径：
 *   spot_plugin_worker.exe --in <handle-hex> --out <handle-hex> <dll-path>
 *
 * 进程只做三件事：按受限搜索标志加载该 DLL、校验入口/导出表/元数据并上报、
 * 按宿主命令调用 initialize/search/shutdown。插件崩溃（包括初始化或元数据阶段）
 * 只会终止本进程，宿主检测到管道关闭/进程退出后隔离并禁用该插件。
 * stdout/stderr 由宿主重定向到 NUL，插件自行打印不会污染协议管道。
 */

namespace {

using spot::services::plugin_ipc::FrameHeader;
using spot::services::plugin_ipc::kCmdInit;
using spot::services::plugin_ipc::kCmdQuit;
using spot::services::plugin_ipc::kCmdSearch;
using spot::services::plugin_ipc::kCmdShutdown;
using spot::services::plugin_ipc::kMaxFramePayload;
using spot::services::plugin_ipc::kMsgError;
using spot::services::plugin_ipc::kMsgHello;
using spot::services::plugin_ipc::kMsgInitResult;
using spot::services::plugin_ipc::kMsgLog;
using spot::services::plugin_ipc::kMsgSearchResult;
using spot::services::plugin_ipc::kMsgShutdownResult;
using spot::services::plugin_ipc::PayloadReader;
using spot::services::plugin_ipc::PayloadWriter;

constexpr std::size_t kMaxTargetBytes = 2048;
constexpr std::size_t kMaxTitleBytes = 512;
constexpr std::size_t kMaxSubtitleBytes = 1024;
constexpr std::size_t kMaxLogBytes = 1024;

std::string BoundedCopy(const char* text, std::size_t capacity) {
    if (text == nullptr || capacity == 0) {
        return {};
    }
    std::size_t length = 0;
    while (length < capacity && text[length] != '\0') {
        ++length;
    }
    return std::string(text, length);
}

class Channel {
  public:
    explicit Channel(HANDLE out) noexcept : out_(out) {}

    void Send(std::uint32_t type, const std::vector<std::uint8_t>& payload) {
        if (payload.size() > kMaxFramePayload) {
            return;
        }
        std::lock_guard lock(mutex_);
        if (!writable_) {
            return;
        }
        const FrameHeader header{type, static_cast<std::uint32_t>(payload.size())};
        if (!WriteAll(&header, sizeof(header)) || (payload.size() != 0 && !WriteAll(payload.data(), payload.size()))) {
            writable_ = false;
        }
    }

  private:
    bool WriteAll(const void* data, std::size_t size) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        std::size_t offset = 0;
        while (offset < size) {
            DWORD written = 0;
            const std::size_t remaining = size - offset;
            const DWORD chunk = static_cast<DWORD>(remaining > 0x10000u ? 0x10000u : remaining);
            if (WriteFile(out_, bytes + offset, chunk, &written, nullptr) == FALSE || written == 0) {
                return false;
            }
            offset += written;
        }
        return true;
    }

    HANDLE out_ = nullptr;
    std::mutex mutex_;
    bool writable_ = true;
};

struct WireResult {
    std::uint32_t score = 0;
    std::uint32_t kind = 0;
    std::string title;
    std::string subtitle;
    std::string target;
};

struct WorkerContext {
    Channel* channel = nullptr;
    spot_plugin_host_api host_api{};
    std::uint32_t granted_capabilities = 0;
    bool searching = false;
    std::size_t limit = 0;
    std::vector<WireResult> results;
    std::mutex mutex;
};

void WorkerLogCallback(void* context, std::uint32_t level, const char* message) {
    auto* state = static_cast<WorkerContext*>(context);
    if (state == nullptr || state->channel == nullptr) {
        return;
    }
    PayloadWriter writer;
    writer.U32(level);
    writer.Str(BoundedCopy(message, kMaxLogBytes));
    state->channel->Send(kMsgLog, writer.Data());
}

int WorkerEmitResultCallback(void* context, const spot_plugin_search_result* result) {
    auto* state = static_cast<WorkerContext*>(context);
    if (state == nullptr || result == nullptr || result->target == nullptr) {
        return 0;
    }
    std::lock_guard lock(state->mutex);
    if (!state->searching || (state->granted_capabilities & SPOT_PLUGIN_CAP_SEARCH_SOURCE) == 0 ||
        state->results.size() >= state->limit) {
        return 0;
    }
    WireResult wire;
    wire.score = result->score;
    wire.kind = result->kind;
    wire.title = BoundedCopy(result->title, kMaxTitleBytes);
    wire.subtitle = BoundedCopy(result->subtitle, kMaxSubtitleBytes);
    wire.target = BoundedCopy(result->target, kMaxTargetBytes);
    if (wire.target.empty()) {
        return 0;
    }
    state->results.push_back(std::move(wire));
    return 1;
}

bool ReadAll(HANDLE in, void* data, std::size_t size) {
    auto* bytes = static_cast<std::uint8_t*>(data);
    std::size_t offset = 0;
    while (offset < size) {
        DWORD read = 0;
        const std::size_t remaining = size - offset;
        const DWORD chunk = static_cast<DWORD>(remaining > 0x10000u ? 0x10000u : remaining);
        if (ReadFile(in, bytes + offset, chunk, &read, nullptr) == FALSE || read == 0) {
            return false;
        }
        offset += read;
    }
    return true;
}

bool ReadFrame(HANDLE in, std::uint32_t& type, std::vector<std::uint8_t>& payload) {
    FrameHeader header{};
    if (!ReadAll(in, &header, sizeof(header))) {
        return false;
    }
    if (header.size > kMaxFramePayload) {
        return false;
    }
    payload.resize(header.size);
    if (header.size != 0 && !ReadAll(in, payload.data(), header.size)) {
        return false;
    }
    type = header.type;
    return true;
}

void SendHelloFailure(Channel& channel, const char* detail) {
    PayloadWriter writer;
    writer.I32(1);
    writer.Str(detail != nullptr ? detail : "plugin rejected");
    channel.Send(kMsgHello, writer.Data());
}

[[noreturn]] void FailSetup(Channel& channel, const char* detail) {
    SendHelloFailure(channel, detail);
    ExitProcess(1);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 6 || std::wcscmp(argv[1], L"--in") != 0 || std::wcscmp(argv[3], L"--out") != 0) {
        return 2;
    }
    wchar_t* end = nullptr;
    const unsigned long long in_value = std::wcstoull(argv[2], &end, 16);
    if (end == argv[2] || *end != L'\0') {
        return 2;
    }
    const unsigned long long out_value = std::wcstoull(argv[4], &end, 16);
    if (end == argv[4] || *end != L'\0') {
        return 2;
    }
    HANDLE in_handle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(in_value));
    HANDLE out_handle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(out_value));
    Channel channel(out_handle);

    /* 受限搜索标志：只从 DLL 所在目录与系统目录解析依赖，不搜索当前工作目录。 */
    HMODULE module =
        LoadLibraryExW(argv[5], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (module == nullptr) {
        char detail[96];
        std::snprintf(detail, sizeof(detail), "LoadLibrary failed (win32=%lu)",
                      static_cast<unsigned long>(GetLastError()));
        FailSetup(channel, detail);
    }

    using PluginEntryFn = const spot_plugin_export* (*)(std::uint32_t);
    FARPROC symbol = GetProcAddress(module, SPOT_PLUGIN_ENTRY_SYMBOL);
    if (symbol == nullptr) {
        FailSetup(channel, "missing spot_plugin_entry export");
    }
    const auto entry_fn = reinterpret_cast<PluginEntryFn>(symbol);
    const spot_plugin_export* export_table = entry_fn(SPOT_PLUGIN_ABI_VERSION);
    if (export_table == nullptr) {
        FailSetup(channel, "incompatible ABI or null export table");
    }
    const spot_plugin_export entry = *export_table;
    if (entry.struct_size < sizeof(spot_plugin_export)) {
        FailSetup(channel, "export struct too small");
    }
    if (entry.abi_version != SPOT_PLUGIN_ABI_VERSION) {
        char detail[96];
        std::snprintf(detail, sizeof(detail), "ABI version mismatch (plugin=%u host=%u)",
                      static_cast<unsigned>(entry.abi_version), static_cast<unsigned>(SPOT_PLUGIN_ABI_VERSION));
        FailSetup(channel, detail);
    }
    if (entry.get_metadata == nullptr) {
        FailSetup(channel, "missing get_metadata export");
    }

    spot_plugin_metadata metadata{};
    metadata.struct_size = static_cast<std::uint32_t>(sizeof(metadata));
    if (entry.get_metadata(&metadata) != 0 || metadata.struct_size < sizeof(spot_plugin_metadata)) {
        FailSetup(channel, "get_metadata failed or returned invalid struct");
    }

    {
        PayloadWriter hello;
        hello.I32(0);
        hello.Str("");
        hello.Bytes(&metadata, sizeof(metadata));
        hello.U32(entry.struct_size);
        hello.U32(entry.abi_version);
        hello.U32(entry.search != nullptr ? 1u : 0u);
        channel.Send(kMsgHello, hello.Data());
    }

    WorkerContext context;
    context.channel = &channel;
    context.host_api.struct_size = sizeof(spot_plugin_host_api);
    context.host_api.abi_version = SPOT_PLUGIN_ABI_VERSION;
    context.host_api.context = &context;
    context.host_api.log = &WorkerLogCallback;
    context.host_api.emit_result = &WorkerEmitResultCallback;

    bool initialized = false;
    std::uint32_t type = 0;
    std::vector<std::uint8_t> payload;
    while (ReadFrame(in_handle, type, payload)) {
        PayloadReader reader(payload.data(), payload.size());
        if (type == kCmdInit) {
            std::uint32_t granted = 0;
            if (!reader.U32(granted) || !reader.AtEnd()) {
                PayloadWriter error;
                error.Str("invalid init command");
                channel.Send(kMsgError, error.Data());
                break;
            }
            context.granted_capabilities = granted;
            context.host_api.granted_capabilities = granted;
            int result = 0;
            if (entry.initialize != nullptr) {
                result = entry.initialize(&context.host_api);
            }
            initialized = result == 0;
            PayloadWriter writer;
            writer.I32(result);
            channel.Send(kMsgInitResult, writer.Data());
        } else if (type == kCmdSearch) {
            std::string query;
            std::uint32_t max_results = 0;
            if (!reader.Str(query) || !reader.U32(max_results) || !reader.AtEnd()) {
                PayloadWriter error;
                error.Str("invalid search command");
                channel.Send(kMsgError, error.Data());
                break;
            }
            std::vector<WireResult> results;
            {
                std::lock_guard lock(context.mutex);
                context.searching = true;
                context.limit = max_results;
                context.results.clear();
            }
            int result = -1;
            if (entry.search != nullptr) {
                result = entry.search(query.c_str(), max_results, &context.host_api);
            }
            {
                std::lock_guard lock(context.mutex);
                context.searching = false;
                results = std::move(context.results);
                context.results.clear();
            }
            PayloadWriter writer;
            writer.I32(result);
            writer.U32(static_cast<std::uint32_t>(results.size()));
            for (const WireResult& wire : results) {
                writer.U32(wire.score);
                writer.U32(wire.kind);
                writer.Str(wire.title);
                writer.Str(wire.subtitle);
                writer.Str(wire.target);
            }
            channel.Send(kMsgSearchResult, writer.Data());
        } else if (type == kCmdShutdown) {
            if (initialized && entry.shutdown != nullptr) {
                entry.shutdown();
            }
            initialized = false;
            PayloadWriter writer;
            writer.I32(0);
            channel.Send(kMsgShutdownResult, writer.Data());
        } else if (type == kCmdQuit) {
            break;
        } else {
            PayloadWriter error;
            error.Str("unknown command");
            channel.Send(kMsgError, error.Data());
            break;
        }
    }
    return 0;
}
