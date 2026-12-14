#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "spot/core/interop.hpp"

namespace spot::platform {

std::string NormalizeSearchText(std::string_view utf8);
std::filesystem::path NormalizeFilePath(const std::filesystem::path& path);
std::uint64_t StablePathId(std::string_view utf8);
std::vector<std::filesystem::path> NormalizeIndexDirectories(std::vector<std::filesystem::path> directories);

struct FileCatalogEntry {
    std::uint64_t id = 0;
    std::uint32_t parent = SPOT_FILE_NO_PARENT;
    spot_item_kind kind = SPOT_ITEM_FILE;
    std::string name;
    std::string search_name;
};

struct UsnRecord {
    std::uint64_t file = 0;
    std::uint64_t parent = 0;
    std::uint32_t attributes = 0;
    std::uint32_t reason = 0;
    std::wstring name;
};

struct UsnCheckpoint {
    std::uint64_t journal_id = 0;
    std::int64_t next_usn = 0;
};
bool IsUsnCheckpointValid(UsnCheckpoint checkpoint, std::uint64_t current_journal, std::int64_t first_usn,
                          std::int64_t lowest_valid_usn, std::int64_t next_usn) noexcept;

/* On-disk USN checkpoints + scoped record set, so a restart can replay the
 * journal instead of enumerating the MFT again when the journal is still valid. */
struct UsnStateRecord {
    std::uint64_t file = 0;
    std::uint64_t parent = 0;
    std::uint32_t attributes = 0;
    std::wstring name;
};
struct UsnStateVolume {
    std::wstring root;
    std::uint64_t journal_id = 0;
    std::int64_t next_usn = 0;
    /* Scope root file references this record set was exported for. Records are
     * only kept inside those subtrees, so a resume is valid only when the saved
     * scopes match the requested ones exactly; otherwise the volume must be
     * enumerated again instead of silently returning an incomplete tree. */
    std::vector<std::uint64_t> scopes;
    /* Excluded file references the record set was pruned with. Changing the
     * exclusion set changes which subtrees are kept, so it must match too. */
    std::vector<std::uint64_t> excluded;
    std::vector<UsnStateRecord> records;
};
bool EncodeUsnState(const std::vector<UsnStateVolume>& volumes, std::vector<std::byte>& out);
spot_status DecodeUsnState(std::span<const std::byte> bytes, std::vector<UsnStateVolume>& out);

/* Includes the initial 8-byte continuation value. Rejects unsupported versions,
 * truncated/misaligned records and out-of-record filenames before reading them. */
spot_status ParseUsnRecords(std::span<const std::byte> buffer, std::vector<UsnRecord>& records);

/* One owner (index worker). Opens watchers before enumeration, keeps NTFS state
 * between updates; destructor cancels and drains pending directory IO. */
class FileCatalog {
  public:
    /* excluded_names are directory names skipped when they appear directly
     * under an index root. Application data trees (chat caches, browser
     * profiles) churn constantly and would otherwise force a full rebuild on
     * every write while adding nothing a user would search for. */
    explicit FileCatalog(std::vector<std::filesystem::path> directories, bool try_ntfs = true,
                         std::vector<std::filesystem::path> excluded = {}, std::filesystem::path usn_state_file = {},
                         std::vector<std::wstring> excluded_names = {});
    ~FileCatalog();
    FileCatalog(const FileCatalog&) = delete;
    FileCatalog& operator=(const FileCatalog&) = delete;

    spot_status Collect(const interop::CancelSource& cancel, std::vector<FileCatalogEntry>& out);
    spot_status CheckChanges(const interop::CancelSource& cancel, bool& changed);
    /* Persist volume checkpoints and scoped records after a successful publish. */
    spot_status SaveState(const interop::CancelSource& cancel) const;
    std::size_t ntfs_volume_count() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace spot::platform
