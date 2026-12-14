#include <gtest/gtest.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "spot/platform/privileged_index.h"

namespace {
using namespace spot::platform;
using namespace std::chrono_literals;

TEST(PrivilegedIndexIpc, RequestAndSnapshotCodecsRoundTrip) {
    const std::vector<std::filesystem::path> roots{L"C:\\Users\\测试\\Documents"};
    const std::vector<std::filesystem::path> excluded{L"C:\\Users\\测试\\Documents\\.cache"};
    const std::vector<std::wstring> excluded_names{L"Tencent Files", L"xwechat_files"};
    const auto request = EncodePrivilegedRequest(roots, excluded, excluded_names);
    std::vector<std::filesystem::path> decoded_roots;
    std::vector<std::filesystem::path> decoded_excluded;
    std::vector<std::wstring> decoded_names;
    ASSERT_EQ(DecodePrivilegedRequest(request, decoded_roots, decoded_excluded, decoded_names), SPOT_OK);
    ASSERT_EQ(decoded_roots, roots);
    ASSERT_EQ(decoded_excluded, excluded);
    ASSERT_EQ(decoded_names, excluded_names);
    EXPECT_EQ(DecodePrivilegedRequest(std::span(request).first(request.size() - 1), decoded_roots, decoded_excluded,
                                      decoded_names),
              SPOT_ERR_PARSE);

    PrivilegedIndexSnapshot snapshot;
    snapshot.status = SPOT_OK;
    snapshot.generation = 99;
    snapshot.entries.push_back({1, SPOT_FILE_NO_PARENT, SPOT_ITEM_FOLDER, "C:\\Test", {}});
    snapshot.entries.push_back({2, 0, SPOT_ITEM_FILE, "报告.txt", "报告.txt"});
    const auto payload = EncodePrivilegedSnapshot(snapshot);
    PrivilegedIndexSnapshot decoded;
    ASSERT_EQ(DecodePrivilegedSnapshot(payload, decoded), SPOT_OK);
    EXPECT_EQ(decoded.status, SPOT_OK);
    EXPECT_EQ(decoded.generation, 99u);
    ASSERT_EQ(decoded.entries.size(), 2u);
    EXPECT_EQ(decoded.entries[1].name, "报告.txt");
    EXPECT_EQ(decoded.entries[1].parent, 0u);

    std::vector<std::byte> invalid = payload;
    PrivilegedIndexSnapshot broken;
    EXPECT_EQ(DecodePrivilegedSnapshot(std::span(invalid).first(invalid.size() - 2), broken), SPOT_ERR_PARSE);
}

TEST(PrivilegedIndexIpc, ServesSnapshotOverRestrictedPipe) {
    const auto root =
        std::filesystem::temp_directory_path() / (L"spot_privileged_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    std::ofstream(root / L"served.txt") << "hello";
    const std::wstring pipe_name = L"\\\\.\\pipe\\SpotSearching.Test." + std::to_wstring(GetCurrentProcessId());
    /* Never touch the real service checkpoint: a private file keeps this test fast
     * and stops it from overwriting the state the installed service relies on. */
    const auto state_file = root / L"usn.state";
    std::atomic<bool> stop{false};
    std::thread server([&] { (void)ServePrivilegedIndex(stop, pipe_name.c_str(), state_file); });

    spot::interop::CancelSource cancel;
    PrivilegedIndexSnapshot snapshot;
    spot_status status = SPOT_ERR_NOT_FOUND;
    /* Enumerating an NTFS volume through MFT can take well over five seconds on a
     * busy disk, so allow a realistic window before declaring the service dead. */
    const auto deadline = std::chrono::steady_clock::now() + 60s;
    bool served = false;
    while (std::chrono::steady_clock::now() < deadline) {
        status = FetchPrivilegedSnapshot({root}, {}, {}, cancel, snapshot, pipe_name.c_str());
        if (status == SPOT_OK && snapshot.status == SPOT_OK) {
            served = true;
            break;
        }
        if (status == SPOT_OK && snapshot.status != SPOT_OK &&
            snapshot.status != static_cast<std::uint32_t>(SPOT_ERR_IO) &&
            snapshot.status != static_cast<std::uint32_t>(SPOT_ERR_NOT_FOUND)) {
            break;
        }
        std::this_thread::sleep_for(10ms);
    }
    stop.store(true, std::memory_order_release);
    server.join();
    std::filesystem::remove_all(root, error);
    ASSERT_EQ(status, SPOT_OK);
    ASSERT_EQ(snapshot.status, static_cast<std::uint32_t>(SPOT_OK));
    EXPECT_TRUE(std::any_of(snapshot.entries.begin(), snapshot.entries.end(),
                            [](const auto& entry) { return entry.name == "served.txt"; }));
    EXPECT_GT(snapshot.generation, 0u);
    (void)served;
}

TEST(PrivilegedIndexIpc, CancelledClientDoesNotConnect) {
    spot::interop::CancelSource cancel;
    cancel.cancel();
    PrivilegedIndexSnapshot snapshot;
    EXPECT_EQ(
        FetchPrivilegedSnapshot({L"C:\\Windows"}, {}, {}, cancel, snapshot, L"\\\\.\\pipe\\SpotSearching.Missing"),
        SPOT_ERR_CANCELLED);
}
} // namespace
