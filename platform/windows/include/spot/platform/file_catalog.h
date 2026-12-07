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

/* Includes the initial 8-byte continuation value. Rejects unsupported versions,
 * truncated/misaligned records and out-of-record filenames before reading them. */
spot_status ParseUsnRecords(std::span<const std::byte> buffer, std::vector<UsnRecord>& records);

/* One owner (index worker). Opens watchers before enumeration, keeps NTFS state
 * between updates; destructor cancels and drains pending directory IO. */
class FileCatalog {
  public:
    explicit FileCatalog(std::vector<std::filesystem::path> directories, bool try_ntfs = true,
                         std::vector<std::filesystem::path> excluded = {});
    ~FileCatalog();
    FileCatalog(const FileCatalog&) = delete;
    FileCatalog& operator=(const FileCatalog&) = delete;

    spot_status Collect(const interop::CancelSource& cancel, std::vector<FileCatalogEntry>& out);
    spot_status CheckChanges(const interop::CancelSource& cancel, bool& changed);
    std::size_t ntfs_volume_count() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace spot::platform
