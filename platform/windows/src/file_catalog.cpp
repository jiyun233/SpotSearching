#include "spot/platform/file_catalog.h"

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "spot/common/log.h"
#include "spot/platform/utf.h"

namespace spot::platform {
namespace {
class Handle {
  public:
    explicit Handle(HANDLE value = INVALID_HANDLE_VALUE) noexcept : value_(value) {}
    ~Handle() {
        if (valid()) {
            CloseHandle(value_);
        }
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            if (valid()) {
                CloseHandle(value_);
            }
            value_ = std::exchange(other.value_, INVALID_HANDLE_VALUE);
        }
        return *this;
    }
    bool valid() const noexcept {
        return value_ != INVALID_HANDLE_VALUE && value_ != nullptr;
    }
    HANDLE get() const noexcept {
        return value_;
    }

  private:
    HANDLE value_;
};

std::wstring Fold(std::wstring_view text) {
    if (text.empty() || text.size() > INT_MAX) {
        return std::wstring{text};
    }
    const int length = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), static_cast<int>(text.size()),
                                     nullptr, 0, nullptr, nullptr, 0);
    if (length <= 0) {
        return std::wstring{text};
    }
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), static_cast<int>(text.size()), result.data(),
                  length, nullptr, nullptr, 0);
    return result;
}

bool Within(std::wstring_view path, std::wstring_view root) {
    return path == root || (path.size() > root.size() && path.starts_with(root) &&
                            (root.ends_with(L"\\") || path[root.size()] == L'\\'));
}

bool Excluded(const std::filesystem::path& path, std::span<const std::filesystem::path> excluded) {
    if (excluded.empty()) {
        return false;
    }
    const auto normalized = NormalizeFilePath(path);
    return std::any_of(excluded.begin(), excluded.end(),
                       [&](const auto& root) { return Within(normalized.native(), root.native()); });
}

/* Names are compared case-insensitively because Windows directory names are.
 * Only a direct child of an index root is considered: a same-named folder
 * nested deeper is a user directory and stays indexed. */
bool NoiseName(std::wstring_view name, std::span<const std::wstring> excluded_names) {
    if (excluded_names.empty()) {
        return false;
    }
    const std::wstring folded = Fold(name);
    return std::any_of(excluded_names.begin(), excluded_names.end(),
                       [&](const std::wstring& candidate) { return candidate == folded; });
}

/* The leading component of a watcher-relative path, e.g. "Tencent Files" for
 * "Tencent Files\123\nt_qq\...". */
std::wstring_view FirstComponent(std::wstring_view relative) {
    const auto separator = relative.find(L'\\');
    return separator == std::wstring_view::npos ? relative : relative.substr(0, separator);
}

/* A hard link is identified by (file, parent, name): one file reference can
 * have several directory entries with different parents and names. */
struct LinkKey {
    std::uint64_t file = 0;
    std::uint64_t parent = 0;
    std::wstring name;

    bool operator==(const LinkKey& other) const noexcept {
        return file == other.file && parent == other.parent && name == other.name;
    }
};

struct LinkKeyHash {
    std::size_t operator()(const LinkKey& key) const noexcept {
        std::size_t hash = std::hash<std::uint64_t>{}(key.file);
        hash ^= std::hash<std::uint64_t>{}(key.parent) + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        hash ^= std::hash<std::wstring>{}(key.name) + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        return hash;
    }
};

bool ReparseDirectory(DWORD attributes) {
    constexpr DWORD mask = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
    return (attributes & mask) == mask;
}

std::uint64_t FileReference(const std::filesystem::path& path) {
    Handle handle{CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!handle.valid() || !GetFileInformationByHandle(handle.get(), &info)) {
        return 0;
    }
    return (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32u) | info.nFileIndexLow;
}

/* File references of the noise directories directly under an index root, so
 * the NTFS path can prune those subtrees by id instead of by path. */
std::vector<std::uint64_t> NoiseReferences(const std::filesystem::path& root,
                                           std::span<const std::wstring> excluded_names) {
    std::vector<std::uint64_t> ids;
    if (excluded_names.empty()) {
        return ids;
    }
    WIN32_FIND_DATAW data{};
    HANDLE finder = FindFirstFileExW((root / L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
                                     FIND_FIRST_EX_LARGE_FETCH);
    if (finder == INVALID_HANDLE_VALUE) {
        return ids;
    }
    do {
        const std::wstring_view name{data.cFileName};
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || name == L"." || name == L".." ||
            ReparseDirectory(data.dwFileAttributes) || !NoiseName(name, excluded_names)) {
            continue;
        }
        const std::uint64_t id = FileReference(root / name);
        if (id != 0) {
            ids.push_back(id);
        }
    } while (FindNextFileW(finder, &data));
    FindClose(finder);
    return ids;
}

struct Watch {
    std::filesystem::path root;
    std::chrono::steady_clock::time_point retry{};
    Handle directory;
    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    OVERLAPPED overlapped{};
    alignas(DWORD) std::array<std::byte, 32768> buffer{};
    bool pending = false;
    std::vector<std::filesystem::path> excluded;
    std::vector<std::wstring> excluded_names;
    explicit Watch(const std::filesystem::path& path, std::vector<std::filesystem::path> exclusions,
                   std::vector<std::wstring> noise_names)
        : root(path), directory(CreateFileW(path.c_str(), FILE_LIST_DIRECTORY,
                                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr)),
          excluded(std::move(exclusions)), excluded_names(std::move(noise_names)) {
        overlapped.hEvent = event.get();
        Arm();
    }
    ~Watch() {
        if (pending) {
            CancelIoEx(directory.get(), &overlapped);
            DWORD bytes = 0;
            GetOverlappedResult(directory.get(), &overlapped, &bytes, TRUE);
        }
    }
    bool Arm() {
        if (!directory.valid() || !event.valid()) {
            return false;
        }
        ResetEvent(event.get());
        pending = ReadDirectoryChangesW(directory.get(), buffer.data(), static_cast<DWORD>(buffer.size()), TRUE,
                                        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                            FILE_NOTIFY_CHANGE_ATTRIBUTES,
                                        nullptr, &overlapped, nullptr) != FALSE;
        return pending;
    }
    bool Changed() {
        if (!pending) {
            const auto now = std::chrono::steady_clock::now();
            if (now < retry) {
                return false;
            }
            retry = now + std::chrono::seconds(30);
            directory = Handle{CreateFileW(root.c_str(), FILE_LIST_DIRECTORY,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr)};
            const bool armed = Arm();
            SPOT_LOG_WARN("watch re-armed after failure: root=%s handle_valid=%d armed=%d error=%lu",
                          ToUtf8(root.native()).c_str(), directory.valid() ? 1 : 0, armed ? 1 : 0, GetLastError());
            return true;
        }
        if (WaitForSingleObject(event.get(), 0) != WAIT_OBJECT_0) {
            return false;
        }
        DWORD bytes = 0;
        const bool success = GetOverlappedResult(directory.get(), &overlapped, &bytes, FALSE) != FALSE;
        bool relevant = !success || bytes == 0;
        std::wstring first;
        for (std::size_t offset = 0; !relevant && offset < bytes;) {
            constexpr auto header_size = offsetof(FILE_NOTIFY_INFORMATION, FileName);
            if (bytes - offset < header_size) {
                relevant = true;
                break;
            }
            FILE_NOTIFY_INFORMATION record{};
            std::memcpy(&record, buffer.data() + offset, header_size);
            if (record.FileNameLength % sizeof(wchar_t) != 0 || record.FileNameLength > bytes - offset - header_size) {
                relevant = true;
                break;
            }
            std::wstring name(record.FileNameLength / sizeof(wchar_t), L'\0');
            std::memcpy(name.data(), buffer.data() + offset + header_size, record.FileNameLength);
            relevant = !Excluded(root / name, excluded) && !NoiseName(FirstComponent(name), excluded_names);
            if (relevant) {
                first = name;
            }
            if (record.NextEntryOffset == 0) {
                break;
            }
            if (record.NextEntryOffset < header_size + record.FileNameLength ||
                record.NextEntryOffset > bytes - offset) {
                relevant = true;
                break;
            }
            offset += record.NextEntryOffset;
        }
        pending = false;
        const bool rearmed = Arm();
        if (relevant) {
            /* Per-notification detail: DEBUG so an active index root does not flood the log. */
            SPOT_LOG_DEBUG("watch change: root=%s bytes=%lu success=%d rearmed=%d first=%s",
                           ToUtf8(root.native()).c_str(), bytes, success ? 1 : 0, rearmed ? 1 : 0,
                           ToUtf8(first).c_str());
        }
        /* Zero bytes / error is also dirty: a full reconciliation handles overflow. */
        return relevant;
    }
};

/* A saved record set only covers the subtrees of the scopes it was exported
 * for, pruned by the exclusions in effect at the time. Resuming is valid only
 * when both sets match exactly; otherwise a whole subtree could be silently
 * missing (or stale noise kept) without any visible error. */
bool SameIds(const std::vector<std::uint64_t>& saved, const std::unordered_set<std::uint64_t>& current) {
    if (saved.size() != current.size()) {
        return false;
    }
    return std::all_of(saved.begin(), saved.end(), [&](std::uint64_t id) { return current.contains(id); });
}

struct Volume {
    std::filesystem::path root;
    Handle handle;
    std::uint64_t journal_id = 0;
    USN next_usn = 0;
    std::unordered_map<LinkKey, UsnRecord, LinkKeyHash> records;
    std::unordered_map<std::uint64_t, std::uint64_t> dir_parent;
    std::unordered_map<std::uint64_t, std::wstring> dir_name;
    std::unordered_set<std::uint64_t> scopes;
    std::unordered_set<std::uint64_t> excluded;

    bool InScope(std::uint64_t id) const {
        for (std::size_t depth = 0; depth < 4096; ++depth) {
            if (excluded.contains(id)) {
                return false;
            }
            if (scopes.contains(id)) {
                return true;
            }
            if (id == 0) {
                return false;
            }
            const auto found = dir_parent.find(id);
            if (found == dir_parent.end() || found->second == id) {
                return false;
            }
            id = found->second;
        }
        return false;
    }

    spot_status QueryJournal(USN_JOURNAL_DATA_V0& journal) const {
        DWORD bytes = 0;
        if (!DeviceIoControl(handle.get(), FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &journal, sizeof(journal), &bytes,
                             nullptr)) {
            return SPOT_ERR_IO;
        }
        return SPOT_OK;
    }

    spot_status ReadChanges(const interop::CancelSource& cancel, bool& changed) {
        USN_JOURNAL_DATA_V0 journal{};
        if (QueryJournal(journal) != SPOT_OK ||
            !IsUsnCheckpointValid({journal_id, next_usn}, journal.UsnJournalID, journal.FirstUsn,
                                  journal.LowestValidUsn, journal.NextUsn)) {
            return SPOT_ERR_IO;
        }
        std::array<std::byte, 65536> buffer{};
        const USN end = journal.NextUsn;
        while (next_usn < end) {
            if (cancel.cancelled()) {
                return SPOT_ERR_CANCELLED;
            }
            READ_USN_JOURNAL_DATA_V0 request{};
            request.StartUsn = next_usn;
            request.ReasonMask = USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_NEW_NAME |
                                 USN_REASON_RENAME_OLD_NAME | USN_REASON_BASIC_INFO_CHANGE |
                                 USN_REASON_HARD_LINK_CHANGE;
            request.UsnJournalID = journal_id;
            DWORD bytes = 0;
            if (!DeviceIoControl(handle.get(), FSCTL_READ_USN_JOURNAL, &request, sizeof(request), buffer.data(),
                                 static_cast<DWORD>(buffer.size()), &bytes, nullptr) ||
                bytes < sizeof(USN)) {
                return SPOT_ERR_IO;
            }
            std::vector<UsnRecord> updates;
            const spot_status parsed = ParseUsnRecords(std::span(buffer).first(bytes), updates);
            if (parsed != SPOT_OK) {
                return parsed;
            }
            USN next = 0;
            std::memcpy(&next, buffer.data(), sizeof(next));
            if (next <= next_usn) {
                return SPOT_ERR_IO;
            }
            for (auto& record : updates) {
                const bool folder = (record.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                const bool touched = InScope(record.file) || InScope(record.parent);
                changed = changed || touched;
                LinkKey key{record.file, record.parent, record.name};
                if ((record.reason & USN_REASON_FILE_DELETE) != 0) {
                    records.erase(key);
                    if (folder) {
                        dir_parent.erase(record.file);
                        dir_name.erase(record.file);
                    }
                } else if ((record.reason & USN_REASON_RENAME_OLD_NAME) != 0) {
                    records.erase(key);
                } else {
                    if (folder) {
                        dir_parent[record.file] = record.parent;
                        dir_name[record.file] = record.name;
                    }
                    records.insert_or_assign(std::move(key), std::move(record));
                }
            }
            next_usn = next;
        }
        return SPOT_OK;
    }

    spot_status OpenHandle() {
        std::wstring device = L"\\\\.\\" + root.native();
        while (device.ends_with(L"\\")) {
            device.pop_back();
        }
        handle = Handle{CreateFileW(device.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, 0, nullptr)};
        return handle.valid() ? SPOT_OK : SPOT_ERR_UNSUPPORTED;
    }

    spot_status EnumerateMft(const interop::CancelSource& cancel) {
        MFT_ENUM_DATA_V0 request{};
        request.HighUsn = std::numeric_limits<USN>::max();
        std::array<std::byte, 65536> buffer{};
        for (;;) {
            if (cancel.cancelled()) {
                return SPOT_ERR_CANCELLED;
            }
            DWORD bytes = 0;
            if (!DeviceIoControl(handle.get(), FSCTL_ENUM_USN_DATA, &request, sizeof(request), buffer.data(),
                                 static_cast<DWORD>(buffer.size()), &bytes, nullptr)) {
                if (GetLastError() == ERROR_HANDLE_EOF) {
                    break;
                }
                return SPOT_ERR_IO;
            }
            std::vector<UsnRecord> batch;
            const spot_status status = ParseUsnRecords(std::span(buffer).first(bytes), batch);
            if (status != SPOT_OK) {
                return status;
            }
            std::uint64_t next = 0;
            std::memcpy(&next, buffer.data(), sizeof(next));
            if (next <= request.StartFileReferenceNumber) {
                return SPOT_ERR_PARSE;
            }
            request.StartFileReferenceNumber = next;
            for (auto& record : batch) {
                if ((record.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    dir_parent[record.file] = record.parent;
                    dir_name[record.file] = record.name;
                }
                records.insert_or_assign(LinkKey{record.file, record.parent, record.name}, std::move(record));
            }
        }
        return SPOT_OK;
    }

    std::wstring FolderPath(std::uint64_t id, std::unordered_map<std::uint64_t, std::wstring>& cache,
                            int depth = 0) const {
        if (id == 0 || depth >= 4096) {
            return {};
        }
        if (const auto cached = cache.find(id); cached != cache.end()) {
            return cached->second;
        }
        const auto name = dir_name.find(id);
        const auto parent = dir_parent.find(id);
        if (name == dir_name.end() || parent == dir_parent.end()) {
            return {};
        }
        std::wstring result;
        if (parent->second == id) {
            result = root.native();
        } else {
            std::wstring base = FolderPath(parent->second, cache, depth + 1);
            if (base.empty()) {
                return {};
            }
            if (!base.ends_with(L'\\')) {
                base.push_back(L'\\');
            }
            result = base + name->second;
        }
        cache.emplace(id, result);
        return result;
    }

    static std::wstring DevicePathToDrive(std::wstring_view link, std::wstring_view device, std::wstring_view drive) {
        std::wstring text{link};
        if (text.starts_with(L"\\\\?\\UNC\\")) {
            return {};
        }
        if (text.starts_with(L"\\\\?\\")) {
            text.erase(0, 4);
        } else if (text.starts_with(L"\\??\\")) {
            text.erase(0, 4);
        }
        if (text.size() >= 2 && text[1] == L':') {
            return Fold(text.substr(0, 2)) == Fold(std::wstring{drive}) ? text : std::wstring{};
        }
        if (!device.empty() && text.size() > device.size() && text[device.size()] == L'\\' &&
            Fold(text.substr(0, device.size())) == Fold(std::wstring{device})) {
            return std::wstring{drive} + text.substr(device.size());
        }
        return {};
    }

    /* MFT enumeration returns only one name for a file with several hard links.
     * Resolve every in-scope file through the file-system API once per open so
     * the initial snapshot contains all links; USN updates maintain them later. */
    spot_status EnumerateHardLinks(const interop::CancelSource& cancel) {
        std::unordered_map<std::uint64_t, std::wstring> paths;
        std::unordered_map<std::wstring, std::uint64_t> folder_by_path;
        for (const auto& [id, parent] : dir_parent) {
            (void)parent;
            if (cancel.cancelled()) {
                return SPOT_ERR_CANCELLED;
            }
            const std::wstring path = FolderPath(id, paths);
            if (!path.empty()) {
                folder_by_path.emplace(Fold(path), id);
            }
        }
        const std::wstring drive = root.native().substr(0, 2);
        std::array<wchar_t, 32768> device_buffer{};
        const wchar_t* device =
            QueryDosDeviceW(drive.c_str(), device_buffer.data(), static_cast<DWORD>(device_buffer.size()))
                ? device_buffer.data()
                : L"";
        std::vector<UsnRecord> files;
        files.reserve(records.size());
        for (const auto& [key, record] : records) {
            (void)key;
            if ((record.attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && InScope(record.parent)) {
                files.push_back(record);
            }
        }
        std::array<wchar_t, 32768> name_buffer{};
        for (const auto& record : files) {
            if (cancel.cancelled()) {
                return SPOT_ERR_CANCELLED;
            }
            const std::wstring parent_path = FolderPath(record.parent, paths);
            if (parent_path.empty() || record.name.empty()) {
                continue;
            }
            std::wstring query = parent_path;
            if (!query.ends_with(L'\\')) {
                query.push_back(L'\\');
            }
            query += record.name;
            DWORD length = static_cast<DWORD>(name_buffer.size());
            HANDLE finder = FindFirstFileNameW(query.c_str(), 0, &length, name_buffer.data());
            if (finder == INVALID_HANDLE_VALUE) {
                continue;
            }
            do {
                if (length > 0 && length < name_buffer.size()) {
                    const std::wstring link =
                        DevicePathToDrive(std::wstring_view{name_buffer.data(), length}, device, drive);
                    const auto slash = link.find_last_of(L'\\');
                    if (!link.empty() && slash != std::wstring::npos && slash + 1 < link.size()) {
                        std::wstring link_parent = link.substr(0, slash);
                        if (link_parent.size() == 2 && link_parent[1] == L':') {
                            link_parent.push_back(L'\\');
                        }
                        const std::wstring link_name = link.substr(slash + 1);
                        const auto folder = folder_by_path.find(Fold(link_parent));
                        if (folder != folder_by_path.end() && InScope(folder->second)) {
                            LinkKey key{record.file, folder->second, link_name};
                            records.insert_or_assign(std::move(key), UsnRecord{record.file, folder->second,
                                                                               record.attributes, 0, link_name});
                        }
                    }
                }
                length = static_cast<DWORD>(name_buffer.size());
            } while (FindNextFileNameW(finder, &length, name_buffer.data()));
            FindClose(finder);
        }
        return SPOT_OK;
    }

    spot_status OpenFull(const interop::CancelSource& cancel) {
        USN_JOURNAL_DATA_V0 journal{};
        if (QueryJournal(journal) != SPOT_OK) {
            return SPOT_ERR_UNSUPPORTED;
        }
        journal_id = journal.UsnJournalID;
        next_usn = journal.NextUsn;
        spot_status status = EnumerateMft(cancel);
        if (status == SPOT_OK) {
            status = EnumerateHardLinks(cancel);
        }
        if (status != SPOT_OK) {
            return status;
        }
        bool ignored = false;
        return ReadChanges(cancel, ignored);
    }

    spot_status Resume(const interop::CancelSource& cancel, const UsnStateVolume& state) {
        if (state.records.empty() || state.next_usn <= 0) {
            return SPOT_ERR_PARSE;
        }
        journal_id = state.journal_id;
        next_usn = state.next_usn;
        records.clear();
        dir_parent.clear();
        dir_name.clear();
        for (const auto& row : state.records) {
            if ((row.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                dir_parent[row.file] = row.parent;
                dir_name[row.file] = row.name;
            }
            records.emplace(LinkKey{row.file, row.parent, row.name},
                            UsnRecord{row.file, row.parent, row.attributes, 0, row.name});
        }
        bool ignored = false;
        return ReadChanges(cancel, ignored);
    }

    UsnStateVolume ExportState() const {
        UsnStateVolume out;
        out.root = root.native();
        out.journal_id = journal_id;
        out.next_usn = next_usn;
        out.scopes.assign(scopes.begin(), scopes.end());
        std::sort(out.scopes.begin(), out.scopes.end());
        out.excluded.assign(excluded.begin(), excluded.end());
        std::sort(out.excluded.begin(), out.excluded.end());
        for (const auto& [key, record] : records) {
            (void)key;
            if (InScope(record.file) || InScope(record.parent)) {
                out.records.push_back({record.file, record.parent, record.attributes, record.name});
            }
        }
        return out;
    }
};

std::uint64_t NameId(std::uint32_t parent, std::string_view name) {
    std::uint64_t hash = 1469598103934665603ull ^ parent;
    for (const unsigned char ch : name) {
        hash = (hash ^ ch) * 1099511628211ull;
    }
    return hash == 0 ? 1 : hash;
}

spot_status ScanDirectory(const std::filesystem::path& root, const interop::CancelSource& cancel,
                          std::span<const std::filesystem::path> excluded, std::span<const std::wstring> excluded_names,
                          std::vector<FileCatalogEntry>& out) {
    const DWORD attributes = GetFileAttributesW(root.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || Excluded(root, excluded)) {
        return SPOT_OK;
    }
    const auto root_ordinal = static_cast<std::uint32_t>(out.size());
    const std::string root_name = ToUtf8(root.native());
    out.push_back({NameId(SPOT_FILE_NO_PARENT, root_name), SPOT_FILE_NO_PARENT, SPOT_ITEM_FOLDER, root_name, {}});
    std::vector<std::pair<std::filesystem::path, std::uint32_t>> pending{{root, root_ordinal}};
    while (!pending.empty()) {
        if (cancel.cancelled()) {
            return SPOT_ERR_CANCELLED;
        }
        auto [directory, parent] = std::move(pending.back());
        pending.pop_back();
        WIN32_FIND_DATAW data{};
        HANDLE finder = FindFirstFileExW((directory / L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch,
                                         nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (finder == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_ACCESS_DENIED) {
                continue;
            }
            return SPOT_ERR_IO;
        }
        do {
            if (cancel.cancelled()) {
                FindClose(finder);
                return SPOT_ERR_CANCELLED;
            }
            const std::wstring_view name{data.cFileName};
            const bool folder = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (name == L"." || name == L".." || ReparseDirectory(data.dwFileAttributes) ||
                (folder && Excluded(directory / name, excluded)) ||
                /* Only a direct child of the index root is treated as noise. */
                (folder && directory == root && NoiseName(name, excluded_names))) {
                continue;
            }
            if (out.size() >= UINT32_MAX) {
                FindClose(finder);
                return SPOT_ERR_BUFFER_TOO_SMALL;
            }
            const std::string utf8 = ToUtf8(name);
            const auto ordinal = static_cast<std::uint32_t>(out.size());
            out.push_back({NameId(parent, utf8), parent, folder ? SPOT_ITEM_FOLDER : SPOT_ITEM_FILE, utf8,
                           NormalizeSearchText(utf8)});
            if (folder) {
                pending.emplace_back(directory / name, ordinal);
            }
        } while (FindNextFileW(finder, &data));
        const DWORD error = GetLastError();
        FindClose(finder);
        if (error != ERROR_NO_MORE_FILES) {
            return SPOT_ERR_IO;
        }
    }
    return SPOT_OK;
}
} // namespace

std::string NormalizeSearchText(std::string_view utf8) {
    return ToUtf8(Fold(FromUtf8(utf8)));
}

std::filesystem::path NormalizeFilePath(const std::filesystem::path& path) {
    std::error_code error;
    auto absolute = std::filesystem::absolute(path, error);
    if (error) {
        return {};
    }
    std::wstring text = absolute.lexically_normal().native();
    std::replace(text.begin(), text.end(), L'/', L'\\');
    if (text.starts_with(L"\\\\?\\UNC\\")) {
        text = L"\\\\" + text.substr(8);
    } else if (text.starts_with(L"\\\\?\\")) {
        text.erase(0, 4);
    }
    while (text.size() > 3 && text.ends_with(L"\\")) {
        text.pop_back();
    }
    return std::filesystem::path{Fold(text)};
}

std::uint64_t StablePathId(std::string_view utf8) {
    const std::string normalized = ToUtf8(NormalizeFilePath(std::filesystem::path{FromUtf8(utf8)}).native());
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char ch : normalized) {
        hash = (hash ^ ch) * 1099511628211ull;
    }
    return hash == 0 ? 1 : hash;
}

std::vector<std::filesystem::path> NormalizeIndexDirectories(std::vector<std::filesystem::path> directories) {
    std::vector<std::filesystem::path> result;
    for (auto& path : directories) {
        if (!path.empty()) {
            auto normalized = NormalizeFilePath(path);
            if (!normalized.empty()) {
                result.push_back(std::move(normalized));
            }
        }
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.native().size() != b.native().size() ? a.native().size() < b.native().size() : a < b;
    });
    std::vector<std::filesystem::path> unique;
    for (auto& path : result) {
        if (std::none_of(unique.begin(), unique.end(),
                         [&](const auto& root) { return Within(path.native(), root.native()); })) {
            unique.push_back(std::move(path));
        }
    }
    return unique;
}

spot_status ParseUsnRecords(std::span<const std::byte> buffer, std::vector<UsnRecord>& records) {
    if (buffer.size() < sizeof(std::uint64_t)) {
        return SPOT_ERR_PARSE;
    }
    for (std::size_t offset = sizeof(std::uint64_t); offset < buffer.size();) {
        if (buffer.size() - offset < offsetof(USN_RECORD_V2, FileName)) {
            return SPOT_ERR_PARSE;
        }
        USN_RECORD_V2 record{};
        std::memcpy(&record, buffer.data() + offset, offsetof(USN_RECORD_V2, FileName));
        if (record.MajorVersion != 2) {
            return SPOT_ERR_UNSUPPORTED;
        }
        if (record.RecordLength < offsetof(USN_RECORD_V2, FileName) || record.RecordLength > buffer.size() - offset ||
            record.RecordLength % 8 != 0 || record.FileNameOffset < offsetof(USN_RECORD_V2, FileName) ||
            record.FileNameOffset % sizeof(wchar_t) != 0 || record.FileNameLength % sizeof(wchar_t) != 0 ||
            record.FileNameOffset > record.RecordLength ||
            record.FileNameLength > record.RecordLength - record.FileNameOffset) {
            return SPOT_ERR_PARSE;
        }
        std::wstring name(record.FileNameLength / sizeof(wchar_t), L'\0');
        std::memcpy(name.data(), buffer.data() + offset + record.FileNameOffset, record.FileNameLength);
        if (name.empty() || name.find_first_of(L"\\/\0", 0, 3) != std::wstring::npos) {
            return SPOT_ERR_PARSE;
        }
        records.push_back({record.FileReferenceNumber, record.ParentFileReferenceNumber, record.FileAttributes,
                           record.Reason, std::move(name)});
        offset += record.RecordLength;
    }
    return SPOT_OK;
}

bool IsUsnCheckpointValid(UsnCheckpoint checkpoint, std::uint64_t current_journal, std::int64_t first_usn,
                          std::int64_t lowest_valid_usn, std::int64_t next_usn) noexcept {
    return checkpoint.journal_id == current_journal && checkpoint.next_usn >= first_usn &&
           checkpoint.next_usn >= lowest_valid_usn && checkpoint.next_usn <= next_usn;
}

namespace {
constexpr char kUsnStateMagic[8] = {'S', 'P', 'O', 'T', 'U', 'S', 'N', '1'};
constexpr std::uint32_t kUsnStateVersion = 3;
constexpr std::size_t kUsnStateMaxText = 32768;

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
void AppendI64(std::vector<std::byte>& out, std::int64_t value) {
    AppendBytes(out, &value, sizeof(value));
}

struct StateReader {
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
    bool I64(std::int64_t& value) {
        return Take(&value, sizeof(value));
    }
};

bool ValidUsnName(const std::wstring& name) {
    if (name.empty() || name.size() > 32767) {
        return false;
    }
    return name.find_first_of(L"\\/\0", 0, 3) == std::wstring::npos;
}
} // namespace

bool EncodeUsnState(const std::vector<UsnStateVolume>& volumes, std::vector<std::byte>& out) {
    out.clear();
    AppendBytes(out, kUsnStateMagic, sizeof(kUsnStateMagic));
    AppendU32(out, kUsnStateVersion);
    AppendU32(out, static_cast<std::uint32_t>(volumes.size()));
    for (const auto& volume : volumes) {
        if (volume.root.empty() || volume.root.size() > kUsnStateMaxText) {
            return false;
        }
        AppendU32(out, static_cast<std::uint32_t>(volume.root.size()));
        AppendBytes(out, volume.root.data(), volume.root.size() * sizeof(wchar_t));
        AppendU64(out, volume.journal_id);
        AppendI64(out, volume.next_usn);
        AppendU64(out, static_cast<std::uint64_t>(volume.scopes.size()));
        for (const std::uint64_t scope : volume.scopes) {
            AppendU64(out, scope);
        }
        AppendU64(out, static_cast<std::uint64_t>(volume.excluded.size()));
        for (const std::uint64_t excluded : volume.excluded) {
            AppendU64(out, excluded);
        }
        AppendU64(out, static_cast<std::uint64_t>(volume.records.size()));
        for (const auto& record : volume.records) {
            if (!ValidUsnName(record.name)) {
                return false;
            }
            AppendU64(out, record.file);
            AppendU64(out, record.parent);
            AppendU32(out, record.attributes);
            AppendU32(out, static_cast<std::uint32_t>(record.name.size()));
            AppendBytes(out, record.name.data(), record.name.size() * sizeof(wchar_t));
        }
    }
    return true;
}

spot_status DecodeUsnState(std::span<const std::byte> bytes, std::vector<UsnStateVolume>& out) {
    out.clear();
    StateReader reader{bytes};
    char magic[8]{};
    if (!reader.Take(magic, sizeof(magic)) || std::memcmp(magic, kUsnStateMagic, sizeof(magic)) != 0) {
        return SPOT_ERR_PARSE;
    }
    std::uint32_t version = 0;
    if (!reader.U32(version)) {
        return SPOT_ERR_PARSE;
    }
    if (version != kUsnStateVersion) {
        return SPOT_ERR_UNSUPPORTED;
    }
    std::uint32_t volume_count = 0;
    if (!reader.U32(volume_count) || volume_count > 1024) {
        return SPOT_ERR_PARSE;
    }
    std::vector<UsnStateVolume> result;
    result.reserve(volume_count);
    for (std::uint32_t i = 0; i < volume_count; ++i) {
        UsnStateVolume volume;
        std::uint32_t root_length = 0;
        if (!reader.U32(root_length) || root_length == 0 || root_length > kUsnStateMaxText) {
            return SPOT_ERR_PARSE;
        }
        volume.root.resize(root_length);
        if (!reader.Take(volume.root.data(), root_length * sizeof(wchar_t)) || !reader.U64(volume.journal_id) ||
            !reader.I64(volume.next_usn)) {
            return SPOT_ERR_PARSE;
        }
        std::uint64_t scope_count = 0;
        if (!reader.U64(scope_count) || scope_count > bytes.size() / 8u) {
            return SPOT_ERR_PARSE;
        }
        volume.scopes.reserve(static_cast<std::size_t>(scope_count));
        for (std::uint64_t s = 0; s < scope_count; ++s) {
            std::uint64_t scope = 0;
            if (!reader.U64(scope)) {
                return SPOT_ERR_PARSE;
            }
            volume.scopes.push_back(scope);
        }
        std::uint64_t excluded_count = 0;
        if (!reader.U64(excluded_count) || excluded_count > bytes.size() / 8u) {
            return SPOT_ERR_PARSE;
        }
        volume.excluded.reserve(static_cast<std::size_t>(excluded_count));
        for (std::uint64_t e = 0; e < excluded_count; ++e) {
            std::uint64_t excluded = 0;
            if (!reader.U64(excluded)) {
                return SPOT_ERR_PARSE;
            }
            volume.excluded.push_back(excluded);
        }
        std::uint64_t record_count = 0;
        if (!reader.U64(record_count) || record_count > bytes.size() / 16u) {
            return SPOT_ERR_PARSE;
        }
        volume.records.reserve(static_cast<std::size_t>(record_count));
        for (std::uint64_t r = 0; r < record_count; ++r) {
            UsnStateRecord record;
            std::uint32_t name_length = 0;
            if (!reader.U64(record.file) || !reader.U64(record.parent) || !reader.U32(record.attributes) ||
                !reader.U32(name_length) || name_length == 0 || name_length > 32767) {
                return SPOT_ERR_PARSE;
            }
            record.name.resize(name_length);
            if (!reader.Take(record.name.data(), name_length * sizeof(wchar_t)) || !ValidUsnName(record.name)) {
                return SPOT_ERR_PARSE;
            }
            volume.records.push_back(std::move(record));
        }
        result.push_back(std::move(volume));
    }
    if (reader.position != bytes.size()) {
        return SPOT_ERR_PARSE;
    }
    out = std::move(result);
    return SPOT_OK;
}

struct FileCatalog::Impl {
    using Children = std::unordered_map<std::uint64_t, std::vector<const UsnRecord*>>;
    std::vector<std::filesystem::path> directories;
    std::vector<std::filesystem::path> excluded;
    std::vector<std::wstring> excluded_names;
    std::map<std::wstring, std::unique_ptr<Volume>> volumes;
    std::vector<std::unique_ptr<Watch>> watches;
    std::filesystem::path state_file;
    bool try_ntfs = true;
    bool initialized = false;

    std::map<std::wstring, UsnStateVolume> LoadStates() const {
        std::map<std::wstring, UsnStateVolume> loaded;
        if (state_file.empty()) {
            return loaded;
        }
        const HANDLE file =
            CreateFileW(state_file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return loaded;
        }
        LARGE_INTEGER size{};
        std::vector<std::byte> bytes;
        if (GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= 512ll * 1024 * 1024) {
            bytes.resize(static_cast<std::size_t>(size.QuadPart));
            DWORD read = 0;
            if (!ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) ||
                read != bytes.size()) {
                bytes.clear();
            }
        }
        CloseHandle(file);
        if (bytes.empty()) {
            return loaded;
        }
        std::vector<UsnStateVolume> states;
        if (DecodeUsnState(bytes, states) != SPOT_OK) {
            SPOT_LOG_WARN("USN 状态文件无法解析，将重新枚举卷");
            return loaded;
        }
        for (auto& state : states) {
            loaded.emplace(state.root, std::move(state));
        }
        return loaded;
    }

    spot_status Initialize(const interop::CancelSource& cancel) {
        volumes.clear();
        watches.clear();
        std::map<std::wstring, std::unique_ptr<Volume>> pending;
        for (const auto& directory : directories) {
            if (Excluded(directory, excluded)) {
                continue;
            }
            watches.push_back(std::make_unique<Watch>(directory, excluded, excluded_names));
            if (!try_ntfs || directory.native().starts_with(L"\\\\")) {
                continue;
            }
            const auto root = directory.root_path();
            const auto key = root.native();
            auto& volume = pending[key];
            if (!volume) {
                volume = std::make_unique<Volume>();
                volume->root = root;
            }
            const auto id = FileReference(directory);
            if (id != 0) {
                volume->scopes.insert(id);
            }
            for (const std::uint64_t noise : NoiseReferences(directory, excluded_names)) {
                volume->excluded.insert(noise);
            }
        }
        if (try_ntfs) {
            for (const auto& directory : excluded) {
                if (directory.native().starts_with(L"\\\\")) {
                    continue;
                }
                const auto found = pending.find(directory.root_path().native());
                if (found == pending.end()) {
                    continue;
                }
                const auto id = FileReference(directory);
                if (id != 0) {
                    found->second->excluded.insert(id);
                }
            }
        }
        const auto loaded = LoadStates();
        for (auto& [key, volume] : pending) {
            const spot_status opened = volume->OpenHandle();
            if (opened == SPOT_ERR_CANCELLED) {
                return opened;
            }
            if (opened != SPOT_OK) {
                continue;
            }
            USN_JOURNAL_DATA_V0 journal{};
            if (volume->QueryJournal(journal) != SPOT_OK) {
                continue;
            }
            bool resumed = false;
            const auto found = loaded.find(key);
            if (found != loaded.end() && !SameIds(found->second.scopes, volume->scopes)) {
                /* Records are only kept inside the scopes they were exported for;
                 * resuming with a different scope set would drop whole subtrees. */
                SPOT_LOG_INFO("USN 状态作用域已变化，重新枚举卷 %s", ToUtf8(key).c_str());
            } else if (found != loaded.end() && !SameIds(found->second.excluded, volume->excluded)) {
                /* A different exclusion set means a different set of subtrees was
                 * pruned; a resume would silently keep or drop whole trees. */
                SPOT_LOG_INFO("USN 状态排除集已变化，重新枚举卷 %s", ToUtf8(key).c_str());
            } else if (found != loaded.end() &&
                       IsUsnCheckpointValid({found->second.journal_id, found->second.next_usn}, journal.UsnJournalID,
                                            journal.FirstUsn, journal.LowestValidUsn, journal.NextUsn)) {
                const spot_status status = volume->Resume(cancel, found->second);
                if (status == SPOT_ERR_CANCELLED) {
                    return status;
                }
                if (status == SPOT_OK) {
                    resumed = true;
                    SPOT_LOG_INFO("USN 检查点恢复卷 %s：%zu 条记录", ToUtf8(key).c_str(), volume->records.size());
                } else {
                    volume->records.clear();
                    volume->dir_parent.clear();
                    volume->dir_name.clear();
                }
            }
            if (!resumed) {
                const spot_status status = volume->OpenFull(cancel);
                if (status == SPOT_ERR_CANCELLED) {
                    return status;
                }
                if (status != SPOT_OK) {
                    continue;
                }
            }
            volumes.emplace(key, std::move(volume));
        }
        initialized = true;
        return SPOT_OK;
    }

    spot_status AppendNtfs(const Children& children, const std::filesystem::path& directory,
                           const interop::CancelSource& cancel, std::vector<FileCatalogEntry>& out) {
        const auto root_id = FileReference(directory);
        const DWORD attributes = GetFileAttributesW(directory.c_str());
        if (root_id == 0 || attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || Excluded(directory, excluded)) {
            return SPOT_OK;
        }
        const auto root_ordinal = static_cast<std::uint32_t>(out.size());
        const std::string root_name = ToUtf8(directory.native());
        out.push_back({root_id, SPOT_FILE_NO_PARENT, SPOT_ITEM_FOLDER, root_name, {}});
        std::vector<std::pair<std::uint64_t, std::uint32_t>> pending{{root_id, root_ordinal}};
        std::unordered_set<std::uint64_t> seen{root_id};
        while (!pending.empty()) {
            if (cancel.cancelled()) {
                return SPOT_ERR_CANCELLED;
            }
            const auto [id, parent] = pending.back();
            pending.pop_back();
            const auto found = children.find(id);
            if (found == children.end()) {
                continue;
            }
            for (const auto* record : found->second) {
                const bool folder = (record->attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                /* Hard links share a file reference but are distinct names; only
                 * directories need cycle protection while walking the tree. */
                if (folder && !seen.insert(record->file).second) {
                    continue;
                }
                if (out.size() >= UINT32_MAX) {
                    return SPOT_ERR_BUFFER_TOO_SMALL;
                }
                const auto ordinal = static_cast<std::uint32_t>(out.size());
                const std::string name = ToUtf8(record->name);
                out.push_back({record->file, parent, folder ? SPOT_ITEM_FOLDER : SPOT_ITEM_FILE, name,
                               NormalizeSearchText(name)});
                if (folder) {
                    pending.emplace_back(record->file, ordinal);
                }
            }
        }
        return SPOT_OK;
    }
};

FileCatalog::FileCatalog(std::vector<std::filesystem::path> directories, bool try_ntfs,
                         std::vector<std::filesystem::path> excluded, std::filesystem::path usn_state_file,
                         std::vector<std::wstring> excluded_names)
    : impl_(std::make_unique<Impl>()) {
    impl_->directories = NormalizeIndexDirectories(std::move(directories));
    impl_->try_ntfs = try_ntfs;
    impl_->excluded = NormalizeIndexDirectories(std::move(excluded));
    impl_->state_file = std::move(usn_state_file);
    /* Folded once so every later comparison is a plain equality check. */
    for (auto& name : excluded_names) {
        if (!name.empty()) {
            impl_->excluded_names.push_back(Fold(name));
        }
    }
}
FileCatalog::~FileCatalog() = default;

spot_status FileCatalog::SaveState(const interop::CancelSource& cancel) const {
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    if (impl_->state_file.empty()) {
        return SPOT_OK;
    }
    if (impl_->volumes.empty()) {
        return SPOT_OK;
    }
    std::vector<UsnStateVolume> states;
    states.reserve(impl_->volumes.size());
    for (const auto& [key, volume] : impl_->volumes) {
        (void)key;
        states.push_back(volume->ExportState());
    }
    std::vector<std::byte> bytes;
    if (!EncodeUsnState(states, bytes)) {
        return SPOT_ERR_INTERNAL;
    }
    std::error_code error;
    if (!impl_->state_file.parent_path().empty()) {
        std::filesystem::create_directories(impl_->state_file.parent_path(), error);
        if (error) {
            return SPOT_ERR_IO;
        }
    }
    auto temporary = impl_->state_file;
    temporary += L".tmp";
    const HANDLE file =
        CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return SPOT_ERR_IO;
    }
    bool written = true;
    for (std::size_t offset = 0; offset < bytes.size();) {
        if (cancel.cancelled()) {
            written = false;
            break;
        }
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1u << 20));
        DWORD done = 0;
        if (!WriteFile(file, bytes.data() + offset, chunk, &done, nullptr) || done != chunk) {
            written = false;
            break;
        }
        offset += done;
    }
    if (written) {
        written = FlushFileBuffers(file) != FALSE;
    }
    CloseHandle(file);
    if (!written) {
        DeleteFileW(temporary.c_str());
        return cancel.cancelled() ? SPOT_ERR_CANCELLED : SPOT_ERR_IO;
    }
    if (!MoveFileExW(temporary.c_str(), impl_->state_file.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        return SPOT_ERR_IO;
    }
    return SPOT_OK;
}

spot_status FileCatalog::Collect(const interop::CancelSource& cancel, std::vector<FileCatalogEntry>& out) {
    out.clear();
    if (!impl_->initialized) {
        const spot_status status = impl_->Initialize(cancel);
        if (status != SPOT_OK) {
            return status;
        }
    }
    std::map<std::wstring, Impl::Children> children;
    for (const auto& [key, volume] : impl_->volumes) {
        auto& tree = children[key];
        for (const auto& item : volume->records) {
            if (cancel.cancelled()) {
                return SPOT_ERR_CANCELLED;
            }
            const UsnRecord& record = item.second;
            if (record.file != record.parent && !ReparseDirectory(record.attributes) &&
                !volume->excluded.contains(record.file)) {
                tree[record.parent].push_back(&record);
            }
        }
    }
    for (const auto& directory : impl_->directories) {
        if (cancel.cancelled()) {
            out.clear();
            return SPOT_ERR_CANCELLED;
        }
        const auto found = impl_->volumes.find(directory.root_path().native());
        const spot_status status = found == impl_->volumes.end()
                                       ? ScanDirectory(directory, cancel, impl_->excluded, impl_->excluded_names, out)
                                       : impl_->AppendNtfs(children.at(found->first), directory, cancel, out);
        if (status != SPOT_OK) {
            out.clear();
            return status;
        }
    }
    return SPOT_OK;
}

spot_status FileCatalog::CheckChanges(const interop::CancelSource& cancel, bool& changed) {
    changed = false;
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    if (!impl_->initialized) {
        /* Enumeration may come from the privileged service, in which case Collect()
         * is never called on this catalog. Initialize here so directory watchers
         * exist, and report the first pass as changed to force the initial build. */
        const spot_status status = impl_->Initialize(cancel);
        if (status != SPOT_OK) {
            return status;
        }
        changed = true;
        return SPOT_OK;
    }
    bool notification = false;
    for (const auto& watch : impl_->watches) {
        notification = watch->Changed() || notification;
    }
    bool volume_change = false;
    for (auto& [root, volume] : impl_->volumes) {
        bool volume_changed = false;
        const spot_status status = volume->ReadChanges(cancel, volume_changed);
        if (status == SPOT_ERR_CANCELLED) {
            return status;
        }
        if (status != SPOT_OK) {
            impl_->initialized = false;
            changed = true;
            SPOT_LOG_WARN("volume change read failed (%s), forcing full rescan", spot_status_name(status));
            return SPOT_OK;
        }
        volume_change = volume_change || volume_changed;
    }
    /* Directory notifications also cover scope roots/ancestors moved or removed. */
    changed = changed || notification || volume_change;
    if (changed) {
        SPOT_LOG_DEBUG("catalog change detected: notification=%d volume=%d watches=%zu volumes=%zu",
                       notification ? 1 : 0, volume_change ? 1 : 0, impl_->watches.size(), impl_->volumes.size());
    }
    return SPOT_OK;
}

std::size_t FileCatalog::ntfs_volume_count() const noexcept {
    return impl_->volumes.size();
}
} // namespace spot::platform
