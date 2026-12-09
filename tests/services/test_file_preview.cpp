#include <gtest/gtest.h>

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "spot/platform/file_preview.h"

namespace {
using namespace spot::platform;

class FilePreviewTest : public testing::Test {
  protected:
    void SetUp() override {
        root = std::filesystem::temp_directory_path() / (L"spot_preview_" + std::to_wstring(GetCurrentProcessId()));
        ASSERT_TRUE(std::filesystem::create_directory(root));
    }

    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    void Write(std::wstring_view name, std::string_view bytes) const {
        std::ofstream file(root / name, std::ios::binary);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        ASSERT_TRUE(file.good());
    }

    std::filesystem::path root;
};

TEST_F(FilePreviewTest, DecodesUnicodeTextAndIgnoresExtensionCase) {
    Write(L"report.TXT", "\xef\xbb\xbf\xe6\x8a\xa5\xe5\x91\x8a\r\n");
    const auto utf8 = ReadFilePreview(root / L"report.TXT");
    EXPECT_EQ(utf8.status, PreviewStatus::Text);
    EXPECT_EQ(utf8.text, L"报告\r\n");
    EXPECT_FALSE(utf8.truncated);

    Write(L"report.md", {"\xfe\xff\x62\xa5\x54\x4a\xd8\x3d\xde\x00", 10});
    const auto utf16 = ReadFilePreview(root / L"report.md");
    EXPECT_EQ(utf16.status, PreviewStatus::Text);
    EXPECT_EQ(utf16.text, L"报告\U0001f600");
}

TEST_F(FilePreviewTest, DropsIncompleteCodePointAtReadLimit) {
    const std::string prefix(32 * 1024 - 2, 'a');
    Write(L"large.txt", prefix + "\xe6\x8a\xa5\n");
    const auto preview = ReadFilePreview(root / L"large.txt");
    EXPECT_EQ(preview.status, PreviewStatus::Text);
    EXPECT_TRUE(preview.truncated);
    EXPECT_EQ(preview.text, std::wstring(prefix.size(), L'a'));
}

TEST_F(FilePreviewTest, RejectsBinaryTextAndInvalidSurrogates) {
    Write(L"binary.txt", {"a\x00z", 3});
    EXPECT_EQ(ReadFilePreview(root / L"binary.txt").status, PreviewStatus::Unsupported);
    Write(L"binary.txt", "a\x01z");
    EXPECT_EQ(ReadFilePreview(root / L"binary.txt").status, PreviewStatus::Unsupported);
    Write(L"binary.txt", {"\xff\xfe\x00\xd8", 4});
    EXPECT_EQ(ReadFilePreview(root / L"binary.txt").status, PreviewStatus::Unsupported);
}

TEST_F(FilePreviewTest, RejectsOversizedImagesAndReportsMissingFiles) {
    Write(L"large.png", "");
    std::filesystem::resize_file(root / L"large.png", 8 * 1024 * 1024 + 1);
    EXPECT_EQ(ReadFilePreview(root / L"large.png").status, PreviewStatus::TooLarge);
    EXPECT_EQ(ReadFilePreview(root / L"missing.png").status, PreviewStatus::Unavailable);
    EXPECT_EQ(ReadFilePreview(root / L"unknown.docx").status, PreviewStatus::Unsupported);
}
} // namespace
