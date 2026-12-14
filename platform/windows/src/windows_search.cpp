#include "spot/platform/windows_search.h"

#include <windows.h>
#include <msdasc.h>
#include <oledb.h>
#include <oledberr.h>
#include <oleauto.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#include "spot/platform/utf.h"

namespace spot::platform {
namespace {

using Microsoft::WRL::ComPtr;

constexpr std::size_t kColumnCount = 5;
constexpr std::size_t kMaxPathChars = 4096;
constexpr std::size_t kMaxNameChars = 512;
constexpr DBROWCOUNT kFetchRows = 16;
constexpr wchar_t kConnectionString[] = L"Provider=Search.CollatorDSO;Extended Properties=\"Application=Windows\";";

constexpr std::wstring_view kWhitespace = L" \t\r\n";

struct RowBuffer {
    DBSTATUS status[kColumnCount]{};
    DBLENGTH length[kColumnCount]{};
    wchar_t path[kMaxPathChars]{};
    wchar_t name[kMaxNameChars]{};
    alignas(8) std::byte size[16]{};
    alignas(8) std::byte modified[16]{};
    alignas(8) std::byte attributes[16]{};
};

/* IColumnsInfo::GetColumnInfo 按 OLE DB 约定用任务分配器释放（IMalloc::Free）。 */
struct MallocDeleter {
    IMalloc* allocator = nullptr;
    void operator()(void* pointer) const noexcept {
        if (allocator != nullptr && pointer != nullptr) {
            allocator->Free(pointer);
        }
    }
};

/*
 * CoInitializeEx for worker threads: MTA is preferred; RPC_E_CHANGED_MODE means
 * the caller already initialized COM (usually STA) and we must not uninitialize it.
 */
class ComInitializer {
  public:
    ComInitializer() noexcept : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE)) {}
    ~ComInitializer() {
        if (SUCCEEDED(result_)) {
            CoUninitialize();
        }
    }
    ComInitializer(const ComInitializer&) = delete;
    ComInitializer& operator=(const ComInitializer&) = delete;

    bool usable() const noexcept {
        return SUCCEEDED(result_) || result_ == RPC_E_CHANGED_MODE;
    }

  private:
    HRESULT result_ = E_FAIL;
};

class DataSourceGuard {
  public:
    explicit DataSourceGuard(IDBInitialize* source) noexcept : source_(source) {}
    ~DataSourceGuard() {
        if (source_ != nullptr) {
            source_->Uninitialize();
        }
    }
    DataSourceGuard(const DataSourceGuard&) = delete;
    DataSourceGuard& operator=(const DataSourceGuard&) = delete;

  private:
    IDBInitialize* source_;
};

std::wstring_view Trim(std::wstring_view text) noexcept {
    const auto first = text.find_first_not_of(kWhitespace);
    if (first == std::wstring_view::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(kWhitespace);
    return text.substr(first, last - first + 1);
}

template <std::size_t N> std::wstring_view TextValue(const wchar_t (&buffer)[N], DBSTATUS status) noexcept {
    if (status != DBSTATUS_S_OK && status != DBSTATUS_S_TRUNCATED) {
        return {};
    }
    std::size_t length = 0;
    while (length < N && buffer[length] != L'\0') {
        ++length;
    }
    return {buffer, length};
}

std::size_t StorageBytes(DBTYPE type) noexcept {
    switch (type) {
    case DBTYPE_I1:
    case DBTYPE_UI1:
        return sizeof(std::uint8_t);
    case DBTYPE_I2:
    case DBTYPE_UI2:
    case DBTYPE_BOOL:
        return 2;
    case DBTYPE_I4:
    case DBTYPE_UI4:
    case DBTYPE_R4:
        return 4;
    case DBTYPE_I8:
    case DBTYPE_UI8:
    case DBTYPE_R8:
    case DBTYPE_FILETIME:
    case DBTYPE_DATE:
        return 8;
    case DBTYPE_DBDATE:
        return sizeof(DBDATE);
    case DBTYPE_DBTIMESTAMP:
        return sizeof(DBTIMESTAMP);
    default:
        return 0;
    }
}

template <typename T> T ReadValue(const void* data) noexcept {
    T value{};
    std::memcpy(&value, data, sizeof(T));
    return value;
}

std::uint64_t IntegerValue(const void* data, DBTYPE type) noexcept {
    switch (type) {
    case DBTYPE_I1: {
        const auto value = ReadValue<std::int8_t>(data);
        return value > 0 ? static_cast<std::uint64_t>(value) : 0;
    }
    case DBTYPE_UI1:
        return ReadValue<std::uint8_t>(data);
    case DBTYPE_I2: {
        const auto value = ReadValue<std::int16_t>(data);
        return value > 0 ? static_cast<std::uint64_t>(value) : 0;
    }
    case DBTYPE_UI2:
        return ReadValue<std::uint16_t>(data);
    case DBTYPE_I4: {
        const auto value = ReadValue<std::int32_t>(data);
        return value > 0 ? static_cast<std::uint64_t>(value) : 0;
    }
    case DBTYPE_UI4:
        return ReadValue<std::uint32_t>(data);
    case DBTYPE_I8: {
        const auto value = ReadValue<std::int64_t>(data);
        return value > 0 ? static_cast<std::uint64_t>(value) : 0;
    }
    case DBTYPE_UI8:
        return ReadValue<std::uint64_t>(data);
    case DBTYPE_BOOL:
        return ReadValue<VARIANT_BOOL>(data) != VARIANT_FALSE ? 1 : 0;
    default:
        return 0;
    }
}

std::uint64_t UnixSecondsFromFileTime(const FILETIME& file_time) noexcept {
    ULARGE_INTEGER ticks{};
    ticks.LowPart = file_time.dwLowDateTime;
    ticks.HighPart = file_time.dwHighDateTime;
    constexpr std::uint64_t kUnixEpochTicks = 11644473600ull * 10000000ull;
    return ticks.QuadPart > kUnixEpochTicks ? (ticks.QuadPart - kUnixEpochTicks) / 10000000ull : 0;
}

std::uint64_t ModifiedUnixSeconds(const void* data, DBTYPE type) noexcept {
    switch (type) {
    case DBTYPE_FILETIME: {
        FILETIME file_time{};
        std::memcpy(&file_time, data, sizeof(file_time));
        return UnixSecondsFromFileTime(file_time);
    }
    case DBTYPE_DATE: {
        SYSTEMTIME system{};
        FILETIME file_time{};
        return VariantTimeToSystemTime(ReadValue<double>(data), &system) != 0 &&
                       SystemTimeToFileTime(&system, &file_time)
                   ? UnixSecondsFromFileTime(file_time)
                   : 0;
    }
    case DBTYPE_DBDATE: {
        const DBDATE value = ReadValue<DBDATE>(data);
        SYSTEMTIME system{};
        system.wYear = static_cast<WORD>(value.year);
        system.wMonth = value.month;
        system.wDay = value.day;
        FILETIME file_time{};
        return SystemTimeToFileTime(&system, &file_time) ? UnixSecondsFromFileTime(file_time) : 0;
    }
    case DBTYPE_DBTIMESTAMP: {
        const DBTIMESTAMP value = ReadValue<DBTIMESTAMP>(data);
        SYSTEMTIME system{};
        system.wYear = static_cast<WORD>(value.year);
        system.wMonth = value.month;
        system.wDay = value.day;
        system.wHour = value.hour;
        system.wMinute = value.minute;
        system.wSecond = value.second;
        system.wMilliseconds = static_cast<WORD>(value.fraction / 10000);
        FILETIME file_time{};
        return SystemTimeToFileTime(&system, &file_time) ? UnixSecondsFromFileTime(file_time) : 0;
    }
    case DBTYPE_I8:
    case DBTYPE_UI8: {
        FILETIME file_time{};
        std::memcpy(&file_time, data, sizeof(file_time));
        return UnixSecondsFromFileTime(file_time);
    }
    default:
        return 0;
    }
}

bool LooksLikeFilesystemPath(std::wstring_view path) noexcept {
    if (path.size() >= 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) {
        const wchar_t drive = path[0];
        return (drive >= L'A' && drive <= L'Z') || (drive >= L'a' && drive <= L'z');
    }
    return path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
}

std::wstring_view FileNameOf(std::wstring_view path) noexcept {
    const auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring_view::npos ? path : path.substr(slash + 1);
}

std::wstring_view ParentOf(std::wstring_view path) noexcept {
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring_view::npos) {
        return {};
    }
    if (slash == 0) {
        return path.substr(0, 1);
    }
    if (slash == 2 && path[1] == L':') {
        return path.substr(0, 3);
    }
    return path.substr(0, slash);
}

spot_status ReadRows(IRowset& rowset, std::size_t limit, const interop::CancelSource& cancel,
                     std::vector<WindowsSearchHit>& out) {
    ComPtr<IColumnsInfo> columns_info;
    HRESULT hr = rowset.QueryInterface(IID_IColumnsInfo, reinterpret_cast<void**>(columns_info.GetAddressOf()));
    if (FAILED(hr)) {
        return SPOT_ERR_IO;
    }
    ComPtr<IMalloc> allocator;
    hr = CoGetMalloc(MEMCTX_TASK, allocator.GetAddressOf());
    if (FAILED(hr) || allocator == nullptr) {
        return SPOT_ERR_IO;
    }

    DBORDINAL column_count = 0;
    DBCOLUMNINFO* raw_columns = nullptr;
    OLECHAR* raw_strings = nullptr;
    hr = columns_info->GetColumnInfo(&column_count, &raw_columns, &raw_strings);
    if (FAILED(hr)) {
        if (raw_strings != nullptr) {
            allocator->Free(raw_strings);
        }
        if (raw_columns != nullptr) {
            allocator->Free(raw_columns);
        }
        return SPOT_ERR_IO;
    }
    const std::unique_ptr<DBCOLUMNINFO, MallocDeleter> columns_owner{raw_columns, MallocDeleter{allocator.Get()}};
    if (raw_strings != nullptr) {
        allocator->Free(raw_strings);
    }
    if (columns_owner == nullptr) {
        return SPOT_ERR_IO;
    }

    /* 书签列（iOrdinal == 0）可能被某些提供程序附加在结果前面，跳过它。 */
    std::array<const DBCOLUMNINFO*, kColumnCount> columns{};
    std::size_t found = 0;
    for (DBORDINAL i = 0; i < column_count && found < kColumnCount; ++i) {
        if (raw_columns[i].iOrdinal == 0) {
            continue;
        }
        columns[found++] = &raw_columns[i];
    }
    if (found != kColumnCount) {
        return SPOT_ERR_IO;
    }

    const DBTYPE size_type = columns[2]->wType;
    const DBTYPE modified_type = columns[3]->wType;
    const DBTYPE attributes_type = columns[4]->wType;
    const std::size_t size_bytes = StorageBytes(size_type);
    const std::size_t modified_bytes = StorageBytes(modified_type);
    const std::size_t attributes_bytes = StorageBytes(attributes_type);
    if (size_bytes == 0 || modified_bytes == 0 || attributes_bytes == 0) {
        return SPOT_ERR_IO;
    }

    std::array<DBBINDING, kColumnCount> bindings{};
    for (std::size_t i = 0; i < kColumnCount; ++i) {
        bindings[i].iOrdinal = columns[i]->iOrdinal;
        bindings[i].obStatus = static_cast<DBBYTEOFFSET>(offsetof(RowBuffer, status) + i * sizeof(DBSTATUS));
        bindings[i].obLength = static_cast<DBBYTEOFFSET>(offsetof(RowBuffer, length) + i * sizeof(DBLENGTH));
        bindings[i].dwPart = static_cast<DBPART>(DBPART_VALUE | DBPART_LENGTH | DBPART_STATUS);
        bindings[i].dwMemOwner = DBMEMOWNER_CLIENTOWNED;
        bindings[i].eParamIO = DBPARAMIO_NOTPARAM;
        bindings[i].bPrecision = columns[i]->bPrecision;
        bindings[i].bScale = columns[i]->bScale;
    }
    const auto bind_text = [&](std::size_t index, DBBYTEOFFSET value_offset, DBLENGTH max_bytes) {
        bindings[index].wType = DBTYPE_WSTR;
        bindings[index].obValue = value_offset;
        bindings[index].cbMaxLen = max_bytes;
    };
    bind_text(0, static_cast<DBBYTEOFFSET>(offsetof(RowBuffer, path)),
              static_cast<DBLENGTH>(kMaxPathChars * sizeof(wchar_t)));
    bind_text(1, static_cast<DBBYTEOFFSET>(offsetof(RowBuffer, name)),
              static_cast<DBLENGTH>(kMaxNameChars * sizeof(wchar_t)));
    bindings[2].wType = size_type;
    bindings[2].obValue = static_cast<DBBYTEOFFSET>(offsetof(RowBuffer, size));
    bindings[2].cbMaxLen = static_cast<DBLENGTH>(size_bytes);
    bindings[3].wType = modified_type;
    bindings[3].obValue = static_cast<DBBYTEOFFSET>(offsetof(RowBuffer, modified));
    bindings[3].cbMaxLen = static_cast<DBLENGTH>(modified_bytes);
    bindings[4].wType = attributes_type;
    bindings[4].obValue = static_cast<DBBYTEOFFSET>(offsetof(RowBuffer, attributes));
    bindings[4].cbMaxLen = static_cast<DBLENGTH>(attributes_bytes);

    ComPtr<IAccessor> accessor;
    hr = rowset.QueryInterface(IID_IAccessor, reinterpret_cast<void**>(accessor.GetAddressOf()));
    if (FAILED(hr)) {
        return SPOT_ERR_IO;
    }
    HACCESSOR handle = 0;
    std::array<DBBINDSTATUS, kColumnCount> bind_status{};
    hr = accessor->CreateAccessor(DBACCESSOR_ROWDATA, kColumnCount, bindings.data(), sizeof(RowBuffer), &handle,
                                  bind_status.data());
    if (FAILED(hr) || handle == 0) {
        if (handle != 0) {
            accessor->ReleaseAccessor(handle, nullptr);
        }
        return SPOT_ERR_IO;
    }
    struct AccessorGuard {
        IAccessor* target;
        HACCESSOR value;
        AccessorGuard(IAccessor* target_in, HACCESSOR value_in) noexcept : target(target_in), value(value_in) {}
        AccessorGuard(const AccessorGuard&) = delete;
        AccessorGuard& operator=(const AccessorGuard&) = delete;
        ~AccessorGuard() {
            if (target != nullptr && value != 0) {
                target->ReleaseAccessor(value, nullptr);
            }
        }
    } accessor_guard{accessor.Get(), handle};
    if (std::ranges::any_of(bind_status, [](DBBINDSTATUS value) { return value != DBBINDSTATUS_OK; })) {
        return SPOT_ERR_IO;
    }

    spot_status status = SPOT_OK;
    bool exhausted = false;
    while (status == SPOT_OK && out.size() < limit && !exhausted) {
        if (cancel.cancelled()) {
            status = SPOT_ERR_CANCELLED;
            break;
        }
        HROW row_handles[kFetchRows] = {};
        HROW* fetched = row_handles;
        DBCOUNTITEM obtained = 0;
        const HRESULT fetch = rowset.GetNextRows(DB_NULL_HCHAPTER, 0, kFetchRows, &obtained, &fetched);
        if (FAILED(fetch)) {
            status = SPOT_ERR_IO;
            break;
        }
        if (fetch == DB_S_ENDOFROWSET) {
            exhausted = true;
        }
        if (obtained == 0) {
            break;
        }
        RowBuffer row{};
        for (DBCOUNTITEM i = 0; i < obtained && out.size() < limit; ++i) {
            if (cancel.cancelled()) {
                status = SPOT_ERR_CANCELLED;
                break;
            }
            row = RowBuffer{};
            const HRESULT data = rowset.GetData(fetched[i], handle, &row);
            if (FAILED(data) || row.status[0] != DBSTATUS_S_OK) {
                continue;
            }
            const std::wstring_view path = TextValue(row.path, row.status[0]);
            if (path.empty() || !LooksLikeFilesystemPath(path)) {
                continue;
            }
            WindowsSearchRow mapped;
            mapped.title = TextValue(row.name, row.status[1]);
            mapped.path = path;
            mapped.directory = (IntegerValue(&row.attributes, attributes_type) &
                                static_cast<std::uint64_t>(FILE_ATTRIBUTE_DIRECTORY)) != 0;
            mapped.size_bytes = row.status[2] == DBSTATUS_S_OK ? IntegerValue(&row.size, size_type) : 0;
            mapped.mtime_unix = row.status[3] == DBSTATUS_S_OK ? ModifiedUnixSeconds(&row.modified, modified_type) : 0;
            out.push_back(MakeWindowsSearchHit(mapped));
        }
        rowset.ReleaseRows(obtained, fetched, nullptr, nullptr, nullptr);
        if (status != SPOT_OK) {
            break;
        }
    }
    return status;
}

spot_status QueryWindowsSearch(const std::wstring& sql, std::size_t limit, const interop::CancelSource& cancel,
                               std::vector<WindowsSearchHit>& out) {
    ComInitializer com;
    if (!com.usable()) {
        return SPOT_ERR_IO;
    }

    ComPtr<IDataInitialize> data_initialize;
    HRESULT hr = CoCreateInstance(CLSID_MSDAINITIALIZE, nullptr, CLSCTX_INPROC_SERVER, IID_IDataInitialize,
                                  reinterpret_cast<void**>(data_initialize.GetAddressOf()));
    if (FAILED(hr)) {
        return SPOT_ERR_UNSUPPORTED;
    }
    ComPtr<IDBInitialize> db_initialize;
    hr = data_initialize->GetDataSource(nullptr, CLSCTX_INPROC_SERVER, kConnectionString, IID_IDBInitialize,
                                        reinterpret_cast<IUnknown**>(db_initialize.GetAddressOf()));
    if (FAILED(hr)) {
        return SPOT_ERR_UNSUPPORTED;
    }
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    if (FAILED(db_initialize->Initialize())) {
        return SPOT_ERR_UNSUPPORTED;
    }
    DataSourceGuard data_source{db_initialize.Get()};

    spot_status status = SPOT_OK;
    {
        ComPtr<IDBCreateSession> create_session;
        hr = db_initialize->QueryInterface(IID_IDBCreateSession,
                                           reinterpret_cast<void**>(create_session.GetAddressOf()));
        if (FAILED(hr)) {
            status = SPOT_ERR_IO;
        }

        ComPtr<IDBCreateCommand> create_command;
        if (status == SPOT_OK) {
            hr = create_session->CreateSession(nullptr, IID_IDBCreateCommand,
                                               reinterpret_cast<IUnknown**>(create_command.GetAddressOf()));
            if (FAILED(hr)) {
                status = SPOT_ERR_IO;
            }
        }

        ComPtr<ICommand> command;
        if (status == SPOT_OK) {
            hr = create_command->CreateCommand(nullptr, IID_ICommand,
                                               reinterpret_cast<IUnknown**>(command.GetAddressOf()));
            if (FAILED(hr)) {
                status = SPOT_ERR_IO;
            }
        }

        ComPtr<ICommandText> command_text;
        if (status == SPOT_OK) {
            hr = command->QueryInterface(IID_ICommandText, reinterpret_cast<void**>(command_text.GetAddressOf()));
            if (FAILED(hr)) {
                status = SPOT_ERR_IO;
            }
        }

        ComPtr<IRowset> rowset;
        if (status == SPOT_OK) {
            hr = command_text->SetCommandText(DBGUID_DEFAULT, sql.c_str());
            if (FAILED(hr)) {
                status = SPOT_ERR_IO;
            }
        }
        if (status == SPOT_OK) {
            if (cancel.cancelled()) {
                status = SPOT_ERR_CANCELLED;
            } else {
                DBROWCOUNT affected = 0;
                hr = command_text->Execute(nullptr, IID_IRowset, nullptr, &affected,
                                           reinterpret_cast<IUnknown**>(rowset.GetAddressOf()));
                if (FAILED(hr)) {
                    status = SPOT_ERR_IO;
                }
            }
        }
        if (status == SPOT_OK && rowset != nullptr) {
            status = ReadRows(*rowset.Get(), limit, cancel, out);
        } else if (status == SPOT_OK) {
            status = SPOT_ERR_IO;
        }
    }

    if (status != SPOT_OK) {
        out.clear();
    }
    return status;
}

} // namespace

std::wstring EscapeWindowsSearchLikePattern(std::wstring_view query) {
    std::wstring escaped;
    escaped.reserve(query.size() * 2);
    for (const wchar_t ch : query) {
        switch (ch) {
        case L'%':
            escaped.append(L"[%]");
            break;
        case L'_':
            escaped.append(L"[_]");
            break;
        case L'[':
            escaped.append(L"[[]");
            break;
        default:
            escaped.push_back(ch);
            break;
        }
    }
    return escaped;
}

std::wstring BuildWindowsSearchSql(std::wstring_view query, std::size_t limit) {
    if (limit == 0) {
        return {};
    }
    std::wstring cleaned;
    cleaned.reserve(query.size());
    for (const wchar_t ch : query) {
        if (ch != L'\0') {
            cleaned.push_back(ch);
        }
    }
    const std::wstring_view trimmed = Trim(cleaned);
    if (trimmed.empty()) {
        return {};
    }

    /* LIKE 通配符与 SQL 字符串字面量分开转义：先转义 pattern，再把单引号写成两个。 */
    const std::wstring pattern = EscapeWindowsSearchLikePattern(trimmed);
    std::wstring sql;
    sql.reserve(256 + pattern.size());
    sql += L"SELECT TOP ";
    sql += std::to_wstring(limit);
    sql += L" System.ItemPathDisplay, System.ItemNameDisplay, System.Size, System.DateModified, "
           L"System.FileAttributes FROM SystemIndex WHERE SCOPE='file:' AND System.ItemNameDisplay LIKE '%";
    for (const wchar_t ch : pattern) {
        if (ch == L'\'') {
            sql.push_back(L'\'');
        }
        sql.push_back(ch);
    }
    sql += L"%'";
    return sql;
}

WindowsSearchHit MakeWindowsSearchHit(const WindowsSearchRow& row) {
    WindowsSearchHit hit;
    if (row.path.empty()) {
        return hit;
    }
    hit.path = ToUtf8(row.path);
    if (hit.path.empty()) {
        return hit;
    }
    const std::wstring_view title = row.title.empty() ? FileNameOf(row.path) : row.title;
    hit.title = ToUtf8(title);
    hit.subtitle = ToUtf8(ParentOf(row.path));
    hit.kind = row.directory ? SPOT_ITEM_FOLDER : SPOT_ITEM_FILE;
    hit.size_bytes = row.size_bytes;
    hit.mtime_unix = row.mtime_unix;
    return hit;
}

spot_status SearchWindowsIndex(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                               std::vector<WindowsSearchHit>& out) noexcept {
    out.clear();
    try {
        if (cancel.cancelled()) {
            return SPOT_ERR_CANCELLED;
        }
        if (limit == 0) {
            return SPOT_OK;
        }
        const std::wstring sql = BuildWindowsSearchSql(FromUtf8(query), limit);
        if (sql.empty()) {
            return SPOT_OK;
        }
        return QueryWindowsSearch(sql, limit, cancel, out);
    } catch (const std::bad_alloc&) {
        out.clear();
        return SPOT_ERR_OUT_OF_MEMORY;
    } catch (...) {
        out.clear();
        return SPOT_ERR_INTERNAL;
    }
}

} // namespace spot::platform
