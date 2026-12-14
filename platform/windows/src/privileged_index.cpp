#include "spot/platform/privileged_index.h"

#include <windows.h>
#include <sddl.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <utility>

#include "spot/common/log.h"
#include "spot/platform/utf.h"

namespace spot::platform {
namespace {
constexpr char kRequestMagic[4] = {'S', 'P', 'R', 'Q'};
constexpr char kResponseMagic[4] = {'S', 'P', 'S', 'R'};
constexpr std::size_t kFrameHeaderSize = sizeof(kRequestMagic) + sizeof(std::uint32_t) + sizeof(std::uint32_t);
constexpr std::size_t kMaxPayload = 512u * 1024u * 1024u;
constexpr std::size_t kMaxRequestPayload = 16u * 1024u * 1024u;

void AppendBytes(std::vector<std::byte>& out, const void* data, std::size_t size) {
    const auto* begin = static_cast<const std::byte*>(data);
    out.insert(out.end(), begin, begin + size);
}
void AppendU32(std::vector<std::byte>& out, std::uint32_t value) {
    AppendBytes(out, &value, sizeof(value));
}
void AppendU64(std::vector<std::byte>& out, std::uint64_t value) {
    AppendBytes(out, &value, sizeof(value));
}

struct Reader {
    std::span<const std::byte> data;
    std::size_t position = 0;

    bool Take(void* dst, std::size_t size) {
        if (position > data.size() || size > data.size() - position) {
            return false;
        }
        std::memcpy(dst, data.data() + position, size);
        position += size;
        return true;
    }
    bool U32(std::uint32_t& value) {
        return Take(&value, sizeof(value));
    }
    bool U64(std::uint64_t& value) {
        return Take(&value, sizeof(value));
    }
};

void AppendPathList(std::vector<std::byte>& out, const std::vector<std::filesystem::path>& paths) {
    AppendU32(out, static_cast<std::uint32_t>(paths.size()));
    for (const auto& path : paths) {
        const std::wstring& text = path.native();
        AppendU32(out, static_cast<std::uint32_t>(text.size()));
        AppendBytes(out, text.data(), text.size() * sizeof(wchar_t));
    }
}

bool DecodePathList(Reader& reader, std::vector<std::filesystem::path>& paths) {
    std::uint32_t count = 0;
    if (!reader.U32(count) || count > 4096) {
        return false;
    }
    paths.clear();
    paths.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t length = 0;
        if (!reader.U32(length) || length == 0 || length > 32767) {
            return false;
        }
        std::wstring text(length, L'\0');
        if (!reader.Take(text.data(), length * sizeof(wchar_t)) ||
            text.find(static_cast<wchar_t>(0)) != std::wstring::npos) {
            return false;
        }
        paths.emplace_back(std::move(text));
    }
    return true;
}

void AppendNameList(std::vector<std::byte>& out, const std::vector<std::wstring>& names) {
    AppendU32(out, static_cast<std::uint32_t>(names.size()));
    for (const std::wstring& name : names) {
        AppendU32(out, static_cast<std::uint32_t>(name.size()));
        AppendBytes(out, name.data(), name.size() * sizeof(wchar_t));
    }
}

bool DecodeNameList(Reader& reader, std::vector<std::wstring>& names) {
    std::uint32_t count = 0;
    if (!reader.U32(count) || count > 4096) {
        return false;
    }
    names.clear();
    names.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t length = 0;
        if (!reader.U32(length) || length == 0 || length > 32767) {
            return false;
        }
        std::wstring text(length, L'\0');
        if (!reader.Take(text.data(), length * sizeof(wchar_t)) ||
            text.find(static_cast<wchar_t>(0)) != std::wstring::npos) {
            return false;
        }
        names.push_back(std::move(text));
    }
    return true;
}

bool IsLocalDrivePath(const std::filesystem::path& path) {
    const std::wstring& text = path.native();
    return text.size() >= 3 && ((text[0] >= L'A' && text[0] <= L'Z') || (text[0] >= L'a' && text[0] <= L'z')) &&
           text[1] == L':' && (text[2] == L'\\' || text[2] == L'/');
}

bool WriteAllBlocking(HANDLE pipe, const void* data, std::size_t size, const std::atomic<bool>* stop) {
    const auto* bytes = static_cast<const char*>(data);
    for (std::size_t offset = 0; offset < size;) {
        if (stop != nullptr && stop->load(std::memory_order_acquire)) {
            return false;
        }
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - offset, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(pipe, bytes + offset, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

bool ReadExactBlocking(HANDLE pipe, void* data, std::size_t size, const std::atomic<bool>* stop) {
    auto* bytes = static_cast<char*>(data);
    for (std::size_t offset = 0; offset < size;) {
        if (stop != nullptr && stop->load(std::memory_order_acquire)) {
            return false;
        }
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - offset, 1u << 20));
        DWORD read = 0;
        if (!ReadFile(pipe, bytes + offset, chunk, &read, nullptr)) {
            return false;
        }
        if (read == 0) {
            return false;
        }
        offset += read;
    }
    return true;
}

std::vector<std::byte> Frame(const char magic[4], std::span<const std::byte> payload) {
    std::vector<std::byte> frame;
    frame.reserve(kFrameHeaderSize + payload.size());
    AppendBytes(frame, magic, 4);
    AppendU32(frame, kPrivilegedIndexProtocolVersion);
    AppendU32(frame, static_cast<std::uint32_t>(payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

bool ParseFrameHeader(const std::byte* header, const char magic[4], std::size_t max_payload,
                      std::size_t& payload_size) {
    char actual_magic[4]{};
    std::memcpy(actual_magic, header, 4);
    if (std::memcmp(actual_magic, magic, 4) != 0) {
        return false;
    }
    std::uint32_t version = 0;
    std::uint32_t length = 0;
    std::memcpy(&version, header + 4, sizeof(version));
    std::memcpy(&length, header + 8, sizeof(length));
    if (version != kPrivilegedIndexProtocolVersion || length > max_payload) {
        return false;
    }
    payload_size = length;
    return true;
}

/* Performs the actual privileged enumeration on the server side. */
std::filesystem::path ServiceStateFile() {
    std::wstring buffer(MAX_PATH, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"ProgramData", buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return {};
    }
    buffer.resize(length);
    return std::filesystem::path{buffer} / L"SpotSearching" / L"usn.state";
}

PrivilegedIndexSnapshot BuildSnapshot(const std::vector<std::filesystem::path>& roots,
                                      const std::vector<std::filesystem::path>& excluded,
                                      const std::vector<std::wstring>& excluded_names,
                                      const std::filesystem::path& state_file) {
    PrivilegedIndexSnapshot snapshot;
    interop::CancelSource cancel;
    const auto started = std::chrono::steady_clock::now();
    FileCatalog catalog(roots, true, excluded, state_file, excluded_names);
    std::vector<FileCatalogEntry> entries;
    const spot_status status = catalog.Collect(cancel, entries);
    if (status == SPOT_OK) {
        const spot_status saved = catalog.SaveState(cancel);
        if (saved != SPOT_OK && saved != SPOT_ERR_CANCELLED) {
            SPOT_LOG_WARN("index service could not persist USN state (%s)", spot_status_name(saved));
        }
    }
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    SPOT_LOG_INFO(
        "index service snapshot: roots=%zu excluded=%zu excluded_names=%zu entries=%zu ntfs_volumes=%zu status=%s "
        "elapsed_ms=%lld",
        roots.size(), excluded.size(), excluded_names.size(), entries.size(), catalog.ntfs_volume_count(),
        spot_status_name(status), static_cast<long long>(elapsed));
    snapshot.status = static_cast<std::uint32_t>(status);
    if (status == SPOT_OK) {
        std::uint64_t hash = 1469598103934665603ull;
        for (const auto& entry : entries) {
            const auto* bytes = reinterpret_cast<const unsigned char*>(entry.name.data());
            for (std::size_t i = 0; i < entry.name.size(); ++i) {
                hash = (hash ^ bytes[i]) * 1099511628211ull;
            }
            hash ^= entry.id;
            hash *= 1099511628211ull;
            hash ^= entry.parent;
            hash *= 1099511628211ull;
        }
        snapshot.generation = hash == 0 ? 1 : hash;
        snapshot.entries = std::move(entries);
    }
    return snapshot;
}

/* The caller's token must have list access to every requested root. */
bool ClientCanListRoots(HANDLE pipe, const std::vector<std::filesystem::path>& roots) {
    if (!ImpersonateNamedPipeClient(pipe)) {
        return false;
    }
    bool allowed = true;
    for (const auto& root : roots) {
        const HANDLE handle =
            CreateFileW(root.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            allowed = false;
            break;
        }
        CloseHandle(handle);
    }
    RevertToSelf();
    return allowed;
}

/* Overlapped waiter so a service stop request can interrupt idle waits. */
bool WaitOverlapped(HANDLE pipe, OVERLAPPED& overlapped, HANDLE event, DWORD& transferred,
                    const std::atomic<bool>* stop) {
    for (;;) {
        const DWORD wait = WaitForSingleObject(event, 100);
        if (wait == WAIT_OBJECT_0) {
            return GetOverlappedResult(pipe, &overlapped, &transferred, FALSE) != FALSE;
        }
        if (wait != WAIT_TIMEOUT) {
            return false;
        }
        if (stop != nullptr && stop->load(std::memory_order_acquire)) {
            CancelIoEx(pipe, &overlapped);
            DWORD ignored = 0;
            GetOverlappedResult(pipe, &overlapped, &ignored, TRUE);
            return false;
        }
    }
}

class PipeConnection {
  public:
    explicit PipeConnection(HANDLE pipe) : pipe_(pipe), event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~PipeConnection() {
        if (event_ != nullptr) {
            CloseHandle(event_);
        }
        if (pipe_ != INVALID_HANDLE_VALUE && pipe_ != nullptr) {
            CloseHandle(pipe_);
        }
    }
    PipeConnection(const PipeConnection&) = delete;
    PipeConnection& operator=(const PipeConnection&) = delete;

    bool Read(void* data, std::size_t size, const std::atomic<bool>* stop) {
        auto* bytes = static_cast<char*>(data);
        for (std::size_t offset = 0; offset < size;) {
            if (stop != nullptr && stop->load(std::memory_order_acquire)) {
                return false;
            }
            OVERLAPPED overlapped{};
            overlapped.hEvent = event_;
            ResetEvent(event_);
            DWORD done = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - offset, 1u << 20));
            if (!ReadFile(pipe_, bytes + offset, chunk, &done, &overlapped)) {
                if (GetLastError() != ERROR_IO_PENDING || !WaitOverlapped(pipe_, overlapped, event_, done, stop)) {
                    return false;
                }
            }
            if (done == 0) {
                return false;
            }
            offset += done;
        }
        return true;
    }

    bool Write(const void* data, std::size_t size, const std::atomic<bool>* stop) {
        const auto* bytes = static_cast<const char*>(data);
        for (std::size_t offset = 0; offset < size;) {
            if (stop != nullptr && stop->load(std::memory_order_acquire)) {
                return false;
            }
            OVERLAPPED overlapped{};
            overlapped.hEvent = event_;
            ResetEvent(event_);
            DWORD done = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - offset, 1u << 20));
            if (!WriteFile(pipe_, bytes + offset, chunk, &done, &overlapped)) {
                if (GetLastError() != ERROR_IO_PENDING || !WaitOverlapped(pipe_, overlapped, event_, done, stop)) {
                    return false;
                }
            }
            if (done == 0) {
                return false;
            }
            offset += done;
        }
        return true;
    }

    HANDLE handle() const noexcept {
        return pipe_;
    }

  private:
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE event_ = nullptr;
};
} // namespace

std::vector<std::byte> EncodePrivilegedRequest(const std::vector<std::filesystem::path>& roots,
                                               const std::vector<std::filesystem::path>& excluded,
                                               const std::vector<std::wstring>& excluded_names) {
    std::vector<std::byte> out;
    AppendPathList(out, roots);
    AppendPathList(out, excluded);
    AppendNameList(out, excluded_names);
    return out;
}

spot_status DecodePrivilegedRequest(std::span<const std::byte> payload, std::vector<std::filesystem::path>& roots,
                                    std::vector<std::filesystem::path>& excluded,
                                    std::vector<std::wstring>& excluded_names) {
    Reader reader{payload};
    if (!DecodePathList(reader, roots) || !DecodePathList(reader, excluded) ||
        !DecodeNameList(reader, excluded_names) || reader.position != payload.size()) {
        return SPOT_ERR_PARSE;
    }
    return SPOT_OK;
}

std::vector<std::byte> EncodePrivilegedSnapshot(const PrivilegedIndexSnapshot& snapshot) {
    std::vector<std::byte> out;
    AppendU32(out, snapshot.status);
    AppendU64(out, snapshot.generation);
    AppendU64(out, static_cast<std::uint64_t>(snapshot.entries.size()));
    for (const auto& entry : snapshot.entries) {
        AppendU64(out, entry.id);
        AppendU32(out, entry.parent);
        AppendU32(out, static_cast<std::uint32_t>(entry.kind));
        AppendU32(out, static_cast<std::uint32_t>(entry.name.size()));
        AppendBytes(out, entry.name.data(), entry.name.size());
        AppendU32(out, static_cast<std::uint32_t>(entry.search_name.size()));
        AppendBytes(out, entry.search_name.data(), entry.search_name.size());
    }
    return out;
}

spot_status DecodePrivilegedSnapshot(std::span<const std::byte> payload, PrivilegedIndexSnapshot& out) {
    out = {};
    Reader reader{payload};
    std::uint32_t status = 0;
    std::uint64_t generation = 0;
    std::uint64_t count = 0;
    if (!reader.U32(status) || !reader.U64(generation) || !reader.U64(count) || count > payload.size() / 16u) {
        return SPOT_ERR_PARSE;
    }
    if (status != SPOT_OK) {
        out.status = status;
        return SPOT_OK;
    }
    out.status = status;
    out.generation = generation;
    out.entries.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) {
        FileCatalogEntry entry;
        std::uint32_t kind = 0;
        std::uint32_t name_length = 0;
        std::uint32_t search_length = 0;
        if (!reader.U64(entry.id) || !reader.U32(entry.parent) || !reader.U32(kind) || !reader.U32(name_length) ||
            name_length > (1u << 20)) {
            return SPOT_ERR_PARSE;
        }
        entry.kind = static_cast<spot_item_kind>(kind);
        entry.name.resize(name_length);
        if (!reader.Take(entry.name.data(), name_length) || !reader.U32(search_length) || search_length > (1u << 20)) {
            return SPOT_ERR_PARSE;
        }
        entry.search_name.resize(search_length);
        if (!reader.Take(entry.search_name.data(), search_length)) {
            return SPOT_ERR_PARSE;
        }
        if (entry.name.empty() || entry.name.find_first_of('\0') != std::string::npos ||
            (entry.parent != SPOT_FILE_NO_PARENT && entry.parent >= i)) {
            return SPOT_ERR_PARSE;
        }
        out.entries.push_back(std::move(entry));
    }
    if (reader.position != payload.size()) {
        return SPOT_ERR_PARSE;
    }
    return SPOT_OK;
}

spot_status FetchPrivilegedSnapshot(const std::vector<std::filesystem::path>& roots,
                                    const std::vector<std::filesystem::path>& excluded,
                                    const std::vector<std::wstring>& excluded_names,
                                    const interop::CancelSource& cancel, PrivilegedIndexSnapshot& out,
                                    const wchar_t* pipe_name) {
    out = {};
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    if (roots.empty()) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    const std::vector<std::byte> payload = EncodePrivilegedRequest(roots, excluded, excluded_names);
    if (payload.size() > kMaxRequestPayload) {
        return SPOT_ERR_BUFFER_TOO_SMALL;
    }
    HANDLE pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (WaitNamedPipeW(pipe_name, 200)) {
            pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        }
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        return SPOT_ERR_NOT_FOUND;
    }
    struct Guard {
        HANDLE handle;
        ~Guard() {
            CloseHandle(handle);
        }
    } guard{pipe};
    const std::vector<std::byte> frame = Frame(kRequestMagic, payload);
    std::atomic<bool> no_stop{false};
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    if (!WriteAllBlocking(pipe, frame.data(), frame.size(), nullptr)) {
        return SPOT_ERR_IO;
    }
    std::byte header[kFrameHeaderSize]{};
    if (!ReadExactBlocking(pipe, header, sizeof(header), nullptr)) {
        return SPOT_ERR_IO;
    }
    std::size_t response_size = 0;
    if (!ParseFrameHeader(header, kResponseMagic, kMaxPayload, response_size)) {
        return SPOT_ERR_UNSUPPORTED;
    }
    std::vector<std::byte> response(response_size);
    if (response_size != 0 && !ReadExactBlocking(pipe, response.data(), response_size, nullptr)) {
        return SPOT_ERR_IO;
    }
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    const spot_status decoded = DecodePrivilegedSnapshot(response, out);
    if (decoded != SPOT_OK) {
        return decoded;
    }
    return SPOT_OK;
}

spot_status ServePrivilegedIndex(const std::atomic<bool>& stop, const wchar_t* pipe_name,
                                 const std::filesystem::path& state_file) {
    const std::filesystem::path checkpoint = state_file.empty() ? ServiceStateFile() : state_file;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)",
                                                              SDDL_REVISION_1, &descriptor, nullptr)) {
        return SPOT_ERR_IO;
    }
    struct DescriptorGuard {
        PSECURITY_DESCRIPTOR value;
        ~DescriptorGuard() {
            LocalFree(value);
        }
    } descriptor_guard{descriptor};
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
    const HANDLE accept_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (accept_event == nullptr) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    struct EventGuard {
        HANDLE value;
        ~EventGuard() {
            CloseHandle(value);
        }
    } event_guard{accept_event};

    for (;;) {
        if (stop.load(std::memory_order_acquire)) {
            break;
        }
        HANDLE pipe = CreateNamedPipeW(pipe_name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                                       1u << 20, 1u << 20, 0, &attributes);
        if (pipe == INVALID_HANDLE_VALUE) {
            std::this_thread::sleep_for(std::chrono::milliseconds{50});
            continue;
        }
        OVERLAPPED overlapped{};
        overlapped.hEvent = accept_event;
        ResetEvent(accept_event);
        bool connected = false;
        if (ConnectNamedPipe(pipe, &overlapped)) {
            connected = true;
        } else {
            const DWORD error = GetLastError();
            if (error == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (error == ERROR_IO_PENDING) {
                for (;;) {
                    const DWORD wait = WaitForSingleObject(accept_event, 100);
                    if (wait == WAIT_OBJECT_0) {
                        DWORD transferred = 0;
                        connected = GetOverlappedResult(pipe, &overlapped, &transferred, FALSE) != FALSE;
                        break;
                    }
                    if (wait != WAIT_TIMEOUT || stop.load(std::memory_order_acquire)) {
                        CancelIoEx(pipe, &overlapped);
                        DWORD transferred = 0;
                        GetOverlappedResult(pipe, &overlapped, &transferred, TRUE);
                        break;
                    }
                }
            }
        }
        if (!connected) {
            CloseHandle(pipe);
            continue;
        }
        {
            PipeConnection connection(pipe);
            std::byte header[kFrameHeaderSize]{};
            if (connection.Read(header, sizeof(header), &stop)) {
                std::size_t request_size = 0;
                if (ParseFrameHeader(header, kRequestMagic, kMaxRequestPayload, request_size)) {
                    std::vector<std::byte> request(request_size);
                    if (request_size == 0 || connection.Read(request.data(), request_size, &stop)) {
                        std::vector<std::filesystem::path> roots;
                        std::vector<std::filesystem::path> excluded;
                        std::vector<std::wstring> excluded_names;
                        PrivilegedIndexSnapshot snapshot;
                        const spot_status decoded = DecodePrivilegedRequest(request, roots, excluded, excluded_names);
                        if (decoded != SPOT_OK) {
                            snapshot.status = static_cast<std::uint32_t>(decoded);
                        } else if (roots.empty()) {
                            snapshot.status = static_cast<std::uint32_t>(SPOT_ERR_INVALID_ARGUMENT);
                        } else if (std::any_of(roots.begin(), roots.end(),
                                               [](const auto& root) { return !IsLocalDrivePath(root); })) {
                            snapshot.status = static_cast<std::uint32_t>(SPOT_ERR_INVALID_ARGUMENT);
                        } else if (!ClientCanListRoots(connection.handle(), roots)) {
                            snapshot.status = static_cast<std::uint32_t>(SPOT_ERR_UNSUPPORTED);
                        } else {
                            snapshot = BuildSnapshot(roots, excluded, excluded_names, checkpoint);
                        }
                        const std::vector<std::byte> payload = EncodePrivilegedSnapshot(snapshot);
                        if (payload.size() <= kMaxPayload) {
                            const std::vector<std::byte> frame = Frame(kResponseMagic, payload);
                            (void)connection.Write(frame.data(), frame.size(), &stop);
                        }
                    }
                }
            }
            DisconnectNamedPipe(pipe);
        }
        /* PipeConnection owns and closes the handle; closing it again here could
         * close an unrelated handle that reused the same value. */
    }
    return SPOT_OK;
}

} // namespace spot::platform
