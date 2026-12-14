#include <gtest/gtest.h>

#include <windows.h>
#include <winioctl.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

#include "spot/platform/file_catalog.h"
#include "spot/platform/utf.h"

namespace {
using namespace spot::platform;

TEST(FileCatalogPaths, NormalizesCaseSeparatorsAndDirectoryBoundaries) {
    EXPECT_EQ(StablePathId("C:/Test/子目录/../REPORT.TXT"), StablePathId("c:\\test\\report.txt"));
    EXPECT_EQ(NormalizeSearchText("ÄBC 报告"), "äbc 报告");
    const auto roots = NormalizeIndexDirectories({L"C:\\Test\\sub", L"c:/TEST/", L"C:\\Testing"});
    ASSERT_EQ(roots.size(), 2u);
    EXPECT_EQ(roots[0], std::filesystem::path(L"c:\\test"));
    EXPECT_EQ(roots[1], std::filesystem::path(L"c:\\testing"));
}

std::vector<std::byte> Buffer(std::wstring_view name) {
    USN_RECORD_V2 record{};
    record.RecordLength =
        static_cast<DWORD>((offsetof(USN_RECORD_V2, FileName) + name.size() * 2 + 7) & ~std::size_t{7});
    record.MajorVersion = 2;
    record.FileNameOffset = static_cast<WORD>(offsetof(USN_RECORD_V2, FileName));
    record.FileNameLength = static_cast<WORD>(name.size() * 2);
    record.FileReferenceNumber = 123;
    record.ParentFileReferenceNumber = 10;
    record.Reason = USN_REASON_RENAME_NEW_NAME;
    std::vector<std::byte> bytes(sizeof(std::uint64_t) + record.RecordLength);
    std::memcpy(bytes.data() + sizeof(std::uint64_t), &record, offsetof(USN_RECORD_V2, FileName));
    std::memcpy(bytes.data() + sizeof(std::uint64_t) + record.FileNameOffset, name.data(), name.size() * 2);
    return bytes;
}

TEST(FileCatalogUsn, ParsesReferencesNamesAndReasons) {
    const auto bytes = Buffer(L"报告.txt");
    std::vector<UsnRecord> records;
    ASSERT_EQ(ParseUsnRecords(bytes, records), SPOT_OK);
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].file, 123u);
    EXPECT_EQ(records[0].parent, 10u);
    EXPECT_EQ(records[0].name, L"报告.txt");
    EXPECT_EQ(records[0].reason, static_cast<std::uint32_t>(USN_REASON_RENAME_NEW_NAME));
}

TEST(FileCatalogUsn, DetectsJournalReplacementTruncationAndInvalidFutureOffsets) {
    EXPECT_TRUE(IsUsnCheckpointValid({7, 100}, 7, 50, 60, 200));
    EXPECT_TRUE(IsUsnCheckpointValid({7, 200}, 7, 50, 60, 200));
    EXPECT_FALSE(IsUsnCheckpointValid({7, 100}, 8, 50, 60, 200));
    EXPECT_FALSE(IsUsnCheckpointValid({7, 49}, 7, 50, 0, 200));
    EXPECT_FALSE(IsUsnCheckpointValid({7, 59}, 7, 50, 60, 200));
    EXPECT_FALSE(IsUsnCheckpointValid({7, 201}, 7, 50, 60, 200));
}

TEST(FileCatalogUsn, RejectsTruncationVersionsAndInvalidFilenameBounds) {
    auto bytes = Buffer(L"report.txt");
    std::vector<UsnRecord> records;
    EXPECT_EQ(ParseUsnRecords(std::span(bytes).first(7), records), SPOT_ERR_PARSE);
    EXPECT_EQ(ParseUsnRecords(std::span(bytes).first(bytes.size() - 1), records), SPOT_ERR_PARSE);
    WORD bad = 3;
    std::memcpy(bytes.data() + 8 + offsetof(USN_RECORD_V2, MajorVersion), &bad, sizeof(bad));
    EXPECT_EQ(ParseUsnRecords(bytes, records), SPOT_ERR_UNSUPPORTED);
    bytes = Buffer(L"report.txt");
    bad = 65534;
    std::memcpy(bytes.data() + 8 + offsetof(USN_RECORD_V2, FileNameLength), &bad, sizeof(bad));
    EXPECT_EQ(ParseUsnRecords(bytes, records), SPOT_ERR_PARSE);
    EXPECT_EQ(ParseUsnRecords(Buffer(L"bad/name"), records), SPOT_ERR_PARSE);
}

class FileCatalogTest : public testing::Test {
  protected:
    void SetUp() override {
        root = std::filesystem::temp_directory_path() / (L"spot_catalog_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code error;
        std::filesystem::remove_all(root, error);
        std::filesystem::create_directories(root / L"sub");
    }
    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    std::filesystem::path root;
};

TEST_F(FileCatalogTest, EnumeratesOnlyConfiguredTreeAndNotifiesRenameDelete) {
    {
        std::ofstream file(root / L"sub" / L"报告.txt");
        file << "sample";
    }
    spot::interop::CancelSource cancel;
    FileCatalog catalog({root, root / L"sub"}, false);
    std::vector<FileCatalogEntry> entries;
    ASSERT_EQ(catalog.Collect(cancel, entries), SPOT_OK);
    ASSERT_EQ(entries.size(), 3u);
    auto index = std::make_unique<spot::interop::FileIndex>();
    for (const auto& entry : entries) {
        ASSERT_EQ(index->add({entry.id, entry.parent, entry.kind, spot::interop::View(entry.name),
                              spot::interop::View(entry.search_name)}),
                  SPOT_OK);
    }
    ASSERT_EQ(index->build(), SPOT_OK);
    std::filesystem::rename(root / L"sub" / L"报告.txt", root / L"sub" / L"renamed.txt");
    bool changed = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!changed && std::chrono::steady_clock::now() < deadline) {
        ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
        if (!changed) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    ASSERT_TRUE(changed);
    ASSERT_EQ(catalog.Collect(cancel, entries), SPOT_OK);
    EXPECT_TRUE(
        std::any_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.name == "renamed.txt"; }));
    std::filesystem::remove(root / L"sub" / L"renamed.txt");
    ASSERT_EQ(catalog.Collect(cancel, entries), SPOT_OK);
    EXPECT_EQ(entries.size(), 2u);
    cancel.cancel();
    EXPECT_EQ(catalog.Collect(cancel, entries), SPOT_ERR_CANCELLED);
    EXPECT_TRUE(entries.empty());
}

TEST_F(FileCatalogTest, ExcludesInternalTreeAndNotificationsWithoutMatchingSiblingPrefix) {
    std::filesystem::create_directories(root / L"internal");
    std::filesystem::create_directories(root / L"internal-other");
    std::ofstream(root / L"internal" / L"secret.txt") << "internal";
    std::ofstream(root / L"internal-other" / L"visible.txt") << "visible";
    spot::interop::CancelSource cancel;
    FileCatalog catalog({root}, false, {root / L"INTERNAL"});
    std::vector<FileCatalogEntry> entries;
    ASSERT_EQ(catalog.Collect(cancel, entries), SPOT_OK);
    EXPECT_EQ(entries.size(), 4u);
    EXPECT_FALSE(std::any_of(entries.begin(), entries.end(),
                             [](const auto& entry) { return entry.name == "secret.txt" || entry.name == "internal"; }));
    std::ofstream(root / L"internal" / L"cache.tmp") << "cache";
    std::filesystem::rename(root / L"internal" / L"cache.tmp", root / L"internal" / L"cache.db");
    for (int i = 0; i < 30; ++i) {
        bool changed = false;
        ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
        ASSERT_FALSE(changed);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::ofstream(root / L"internal-other" / L"new.txt") << "visible";
    bool changed = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!changed && std::chrono::steady_clock::now() < deadline) {
        ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
        if (!changed) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    EXPECT_TRUE(changed);
}

TEST_F(FileCatalogTest, ExcludingAncestorSkipsConfiguredRoot) {
    spot::interop::CancelSource cancel;
    FileCatalog catalog({root / L"sub"}, false, {root});
    std::vector<FileCatalogEntry> entries;
    ASSERT_EQ(catalog.Collect(cancel, entries), SPOT_OK);
    EXPECT_TRUE(entries.empty());
    bool changed = false;
    ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
    EXPECT_FALSE(changed);
}

/* Enumeration may come from the privileged service, in which case Collect() is
 * never called on this catalog. CheckChanges has to establish the watchers on
 * its own, otherwise every poll looks changed and the index rebuilds forever. */
TEST_F(FileCatalogTest, CheckChangesEstablishesWatchersWithoutCollect) {
    spot::interop::CancelSource cancel;
    FileCatalog catalog({root}, false);
    bool changed = false;
    ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
    EXPECT_TRUE(changed);
    for (int i = 0; i < 30; ++i) {
        ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
        ASSERT_FALSE(changed);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::ofstream(root / L"sub" / L"new.txt") << "new";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!changed && std::chrono::steady_clock::now() < deadline) {
        ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
        if (!changed) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    EXPECT_TRUE(changed);
}

TEST_F(FileCatalogTest, EnumeratesAllHardLinksThroughDirectoryWalk) {
    const auto first = root / L"first.txt";
    std::ofstream(first) << "linked";
    const auto second = root / L"sub" / L"second.txt";
    ASSERT_NE(CreateHardLinkW(second.c_str(), first.c_str(), nullptr), 0);
    spot::interop::CancelSource cancel;
    FileCatalog catalog({root}, false);
    std::vector<FileCatalogEntry> entries;
    ASSERT_EQ(catalog.Collect(cancel, entries), SPOT_OK);
    const auto count = std::count_if(entries.begin(), entries.end(), [](const auto& entry) {
        return entry.name == "first.txt" || entry.name == "second.txt";
    });
    EXPECT_EQ(count, 2);
}

/* Application data trees under an index root are skipped by name. Only a direct
 * child matches: a same-named folder nested deeper is a user directory. */
TEST_F(FileCatalogTest, SkipsNoiseDirectoriesOnlyDirectlyUnderRoot) {
    std::filesystem::create_directories(root / L"Tencent Files" / L"123" / L"nt_qq");
    std::filesystem::create_directories(root / L"sub" / L"Tencent Files");
    std::filesystem::create_directories(root / L"tencent files-other");
    std::ofstream(root / L"Tencent Files" / L"123" / L"nt_qq" / L"cache.dat") << "noise";
    std::ofstream(root / L"sub" / L"Tencent Files" / L"nested.txt") << "kept";
    std::ofstream(root / L"tencent files-other" / L"sibling.txt") << "kept";
    std::ofstream(root / L"visible.txt") << "kept";
    spot::interop::CancelSource cancel;
    /* The configured name is deliberately lower case to pin case-insensitivity. */
    FileCatalog catalog({root}, false, {}, {}, {L"tencent files"});
    std::vector<FileCatalogEntry> entries;
    ASSERT_EQ(catalog.Collect(cancel, entries), SPOT_OK);
    const auto has = [&](std::string_view name) {
        return std::any_of(entries.begin(), entries.end(), [&](const auto& entry) { return entry.name == name; });
    };
    EXPECT_TRUE(has("visible.txt"));
    EXPECT_TRUE(has("nested.txt"));
    EXPECT_TRUE(has("sibling.txt"));
    EXPECT_FALSE(has("cache.dat"));
    EXPECT_FALSE(has("123"));
    EXPECT_FALSE(has("nt_qq"));
}

/* Writes inside a noise directory must not make the index dirty, otherwise the
 * chat caches that motivated the exclusion would still force a rebuild. */
TEST_F(FileCatalogTest, IgnoresNotificationsInsideNoiseDirectories) {
    std::filesystem::create_directories(root / L"xwechat_files" / L"wxid");
    std::ofstream(root / L"xwechat_files" / L"wxid" / L"session.db") << "one";
    spot::interop::CancelSource cancel;
    FileCatalog catalog({root}, false, {}, {}, {L"xwechat_files"});
    std::vector<FileCatalogEntry> entries;
    ASSERT_EQ(catalog.Collect(cancel, entries), SPOT_OK);
    bool changed = false;
    ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
    for (int i = 0; i < 30; ++i) {
        ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
        ASSERT_FALSE(changed);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::ofstream(root / L"xwechat_files" / L"wxid" / L"session.db") << "rewritten";
    std::ofstream(root / L"xwechat_files" / L"wxid" / L"thumb.jpg") << "new";
    for (int i = 0; i < 30; ++i) {
        ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
        ASSERT_FALSE(changed);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    /* A write outside the noise tree still has to be reported. */
    std::ofstream(root / L"real.txt") << "visible";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!changed && std::chrono::steady_clock::now() < deadline) {
        ASSERT_EQ(catalog.CheckChanges(cancel, changed), SPOT_OK);
        if (!changed) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    EXPECT_TRUE(changed);
}

TEST(FileCatalogState, EncodesAndDecodesScopedUsnState) {
    std::vector<UsnStateVolume> states(1);
    states[0].root = L"c:\\";
    states[0].journal_id = 42;
    states[0].next_usn = 900;
    states[0].scopes = {5, 77};
    states[0].excluded = {31, 32};
    states[0].records.push_back({10, 5, 0x20, L"folder"});
    states[0].records.push_back({11, 10, 0, L"报告.txt"});
    std::vector<std::byte> bytes;
    ASSERT_TRUE(EncodeUsnState(states, bytes));
    std::vector<UsnStateVolume> decoded;
    ASSERT_EQ(DecodeUsnState(bytes, decoded), SPOT_OK);
    ASSERT_EQ(decoded.size(), 1u);
    EXPECT_EQ(decoded[0].root, L"c:\\");
    EXPECT_EQ(decoded[0].journal_id, 42u);
    EXPECT_EQ(decoded[0].next_usn, 900);
    EXPECT_EQ(decoded[0].scopes, states[0].scopes);
    EXPECT_EQ(decoded[0].excluded, states[0].excluded);
    ASSERT_EQ(decoded[0].records.size(), 2u);
    EXPECT_EQ(decoded[0].records[1].name, L"报告.txt");

    EXPECT_EQ(DecodeUsnState(std::span(bytes).first(bytes.size() - 1), decoded), SPOT_ERR_PARSE);
    bytes[0] = std::byte{'X'};
    EXPECT_EQ(DecodeUsnState(bytes, decoded), SPOT_ERR_PARSE);

    states[0].records.push_back({12, 10, 0, L"bad/name"});
    EXPECT_FALSE(EncodeUsnState(states, bytes));
}

/* A state file written by an older format must be rejected rather than
 * misread: the record layout changed when the exclusion set was added. */
TEST(FileCatalogState, RejectsStateFromOlderFormatVersion) {
    std::vector<UsnStateVolume> states(1);
    states[0].root = L"c:\\";
    states[0].journal_id = 42;
    states[0].next_usn = 900;
    states[0].scopes = {5};
    states[0].records.push_back({10, 5, 0x20, L"folder"});
    std::vector<std::byte> bytes;
    ASSERT_TRUE(EncodeUsnState(states, bytes));
    /* Version sits right after the 8-byte magic. */
    std::uint32_t stale = 2;
    std::memcpy(bytes.data() + 8, &stale, sizeof(stale));
    std::vector<UsnStateVolume> decoded;
    EXPECT_EQ(DecodeUsnState(bytes, decoded), SPOT_ERR_UNSUPPORTED);
}

TEST_F(FileCatalogTest, NtfsVolumeResumeAcrossRestartWhenElevated) {
    std::ofstream(root / L"sub" / L"before.txt") << "one";
    spot::interop::CancelSource cancel;
    const auto state = root / L"usn.state";
    {
        FileCatalog catalog({root}, true, {}, state);
        std::vector<FileCatalogEntry> entries;
        ASSERT_EQ(catalog.Collect(cancel, entries), SPOT_OK);
        if (catalog.ntfs_volume_count() == 0) {
            GTEST_SKIP() << "requires a privileged token to open the NTFS volume";
        }
        ASSERT_EQ(catalog.SaveState(cancel), SPOT_OK);
        EXPECT_TRUE(std::filesystem::exists(state));
    }
    std::ofstream(root / L"sub" / L"after.txt") << "two";
    {
        FileCatalog resumed({root}, true, {}, state);
        std::vector<FileCatalogEntry> entries;
        ASSERT_EQ(resumed.Collect(cancel, entries), SPOT_OK);
        EXPECT_GT(resumed.ntfs_volume_count(), 0u);
        EXPECT_TRUE(
            std::any_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.name == "after.txt"; }));
    }
    /* A state exported for a different scope only holds that scope's subtrees.
     * Resuming it would silently drop everything outside it, so the volume has
     * to be enumerated again. */
    std::filesystem::create_directories(root / L"other");
    std::ofstream(root / L"other" / L"elsewhere.txt") << "three";
    {
        FileCatalog scoped({root / L"other"}, true, {}, state);
        std::vector<FileCatalogEntry> entries;
        ASSERT_EQ(scoped.Collect(cancel, entries), SPOT_OK);
        ASSERT_GT(scoped.ntfs_volume_count(), 0u);
        ASSERT_EQ(scoped.SaveState(cancel), SPOT_OK);
    }
    {
        FileCatalog mismatched({root}, true, {}, state);
        std::vector<FileCatalogEntry> entries;
        ASSERT_EQ(mismatched.Collect(cancel, entries), SPOT_OK);
        EXPECT_TRUE(
            std::any_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.name == "after.txt"; }));
    }
}
} // namespace
