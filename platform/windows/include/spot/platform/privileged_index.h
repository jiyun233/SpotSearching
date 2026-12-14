#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include "spot/core/interop.hpp"
#include "spot/platform/file_catalog.h"

/*
 * Restricted IPC between the unprivileged launcher and the optional
 * SpotIndexService (LocalSystem) that can read NTFS MFT/USN journals.
 *
 * Security model:
 *   - the pipe rejects remote clients and only accepts authenticated local users;
 *   - every requested root is checked under the client's impersonated token
 *     before the service (as LocalSystem) enumerates it;
 *   - only directories that the caller could already list are returned.
 */
namespace spot::platform {

inline constexpr const wchar_t* kPrivilegedIndexPipeName = L"\\\\.\\pipe\\SpotSearching.IndexService";
inline constexpr const wchar_t* kPrivilegedIndexServiceName = L"SpotSearchingIndexService";
inline constexpr std::uint32_t kPrivilegedIndexProtocolVersion = 2;

struct PrivilegedIndexSnapshot {
    std::uint32_t status = 0; /* spot_status */
    std::uint64_t generation = 0;
    std::vector<FileCatalogEntry> entries;
};

/* Frame codecs are exposed so the wire format can be unit tested without a pipe. */
std::vector<std::byte> EncodePrivilegedRequest(const std::vector<std::filesystem::path>& roots,
                                               const std::vector<std::filesystem::path>& excluded,
                                               const std::vector<std::wstring>& excluded_names);
spot_status DecodePrivilegedRequest(std::span<const std::byte> payload, std::vector<std::filesystem::path>& roots,
                                    std::vector<std::filesystem::path>& excluded,
                                    std::vector<std::wstring>& excluded_names);
std::vector<std::byte> EncodePrivilegedSnapshot(const PrivilegedIndexSnapshot& snapshot);
spot_status DecodePrivilegedSnapshot(std::span<const std::byte> payload, PrivilegedIndexSnapshot& out);

/* Client side. Returns SPOT_ERR_NOT_FOUND when the service is not running,
 * SPOT_ERR_UNSUPPORTED when the peer protocol/version does not match.
 * excluded_names only narrows the result, so the service may apply it as sent. */
spot_status FetchPrivilegedSnapshot(const std::vector<std::filesystem::path>& roots,
                                    const std::vector<std::filesystem::path>& excluded,
                                    const std::vector<std::wstring>& excluded_names,
                                    const interop::CancelSource& cancel, PrivilegedIndexSnapshot& out,
                                    const wchar_t* pipe_name = kPrivilegedIndexPipeName);

/* Server side. Blocks until stop becomes true; handles one client at a time.
 * state_file overrides the shared USN checkpoint (empty keeps the service default);
 * tests pass a private path so they never read or overwrite the real service state. */
spot_status ServePrivilegedIndex(const std::atomic<bool>& stop, const wchar_t* pipe_name = kPrivilegedIndexPipeName,
                                 const std::filesystem::path& state_file = {});

} // namespace spot::platform
