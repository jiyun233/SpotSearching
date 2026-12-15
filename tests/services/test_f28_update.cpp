#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "spot/platform/crypto.h"
#include "spot/platform/diagnostics.h"
#include "spot/platform/http_client.h"
#include "spot/platform/paths.h"
#include "spot/services/update_service.h"

namespace {

using spot::interop::CancelSource;
using spot::platform::HttpClient;
using spot::platform::HttpRequest;
using spot::platform::HttpResponse;
using spot::services::CachedInstaller;
using spot::services::UpdateRelease;
using spot::services::UpdateService;

constexpr std::string_view kAbcSha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
constexpr std::string_view kInstallerUrl = "https://example.com/SpotSearching-Setup-0.2.0.exe";

class FakeHttpClient final : public HttpClient {
  public:
    HttpResponse Send(const HttpRequest& request, const CancelSource* cancel) override {
        requests.push_back(request);
        if (cancel != nullptr && cancel->cancelled()) {
            return HttpResponse{.status = SPOT_ERR_CANCELLED, .http_status = 0, .body = {}};
        }
        if (!request.download_path.empty()) {
            std::ofstream stream(request.download_path, std::ios::binary | std::ios::trunc);
            stream.write(download_body.data(), static_cast<std::streamsize>(download_body.size()));
            stream.close();
            return HttpResponse{.status = SPOT_OK, .http_status = 200, .body = {}};
        }
        return response;
    }

    std::vector<HttpRequest> requests;
    HttpResponse response{.status = SPOT_OK, .http_status = 200, .body = {}};
    std::string download_body = "abc";
};

std::string Manifest(std::string_view version, std::string_view channel = "stable",
                     std::string_view url = kInstallerUrl, std::string_view sha = kAbcSha256,
                     bool signature_required = false) {
    std::string json = R"({"version":")";
    json += version;
    json += R"(","channel":")";
    json += channel;
    json += R"(","installerUrl":")";
    json += url;
    json += R"(","sha256":")";
    json += sha;
    json += R"(","signatureRequired":)";
    json += signature_required ? "true" : "false";
    json += "}";
    return json;
}

class F28Test : public ::testing::Test {
  protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        root_ = std::filesystem::temp_directory_path() /
                ("spot_f28_" + std::string(info->test_suite_name()) + "_" + std::string(info->name()));
        std::error_code error;
        std::filesystem::remove_all(root_, error);
        ASSERT_TRUE(std::filesystem::create_directories(root_ / "update" / "cache", error));
        ASSERT_FALSE(error);
    }

    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }

    std::filesystem::path WriteFile(const std::filesystem::path& relative, std::string_view content) {
        const auto path = root_ / relative;
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream.write(content.data(), static_cast<std::streamsize>(content.size()));
        stream.close();
        return path;
    }

    std::filesystem::path root_;
};

TEST_F(F28Test, VersionComparisonHandlesNumericAndPrereleaseParts) {
    EXPECT_LT(UpdateService::CompareVersions("0.1.0", "0.2.0"), 0);
    EXPECT_LT(UpdateService::CompareVersions("0.1.0", "0.1.1"), 0);
    EXPECT_EQ(UpdateService::CompareVersions("v0.2.0", "0.2.0"), 0);
    EXPECT_GT(UpdateService::CompareVersions("1.0.0", "1.0.0-beta"), 0);
    EXPECT_LT(UpdateService::CompareVersions("1.0.0-alpha", "1.0.0-beta"), 0);
    EXPECT_EQ(UpdateService::CompareVersions("not-a-version", "1.0.0"), 0);
}

TEST_F(F28Test, ManifestParsingRequiresHttpsAndDigest) {
    UpdateRelease release;
    std::string error;
    ASSERT_TRUE(UpdateService::ParseManifest(Manifest("0.2.0"), &release, &error)) << error;
    EXPECT_EQ(release.version, "0.2.0");
    EXPECT_EQ(release.channel, "stable");
    EXPECT_EQ(release.installer_url, kInstallerUrl);
    EXPECT_EQ(release.sha256, kAbcSha256);
    EXPECT_FALSE(release.signature_required);

    EXPECT_FALSE(UpdateService::ParseManifest(Manifest("0.2.0", "stable", "http://example.com/setup.exe"), &release));
    EXPECT_FALSE(UpdateService::ParseManifest(Manifest("0.2.0", "stable", kInstallerUrl, "1234"), &release));
    EXPECT_FALSE(UpdateService::ParseManifest(Manifest("bad", "stable"), &release));
    EXPECT_FALSE(UpdateService::ParseManifest("{}", &release));
}

TEST_F(F28Test, CheckForUpdateComparesVersionAndChannel) {
    auto http = std::make_shared<FakeHttpClient>();
    UpdateService service{http, root_ / "update", "0.1.0"};
    http->response.body = Manifest("0.2.0");

    const auto newer = service.CheckForUpdate("https://example.com/latest.json", "stable");
    ASSERT_EQ(newer.status, SPOT_OK);
    EXPECT_TRUE(newer.available);
    EXPECT_EQ(newer.release.version, "0.2.0");
    ASSERT_FALSE(http->requests.empty());
    EXPECT_EQ(http->requests.back().url, "https://example.com/latest.json");
    EXPECT_EQ(http->requests.back().method, "GET");

    http->response.body = Manifest("0.1.0");
    const auto current = service.CheckForUpdate("https://example.com/latest.json", "stable");
    ASSERT_EQ(current.status, SPOT_OK);
    EXPECT_FALSE(current.available);

    http->response.body = Manifest("0.2.0", "beta");
    const auto other_channel = service.CheckForUpdate("https://example.com/latest.json", "stable");
    ASSERT_EQ(other_channel.status, SPOT_OK);
    EXPECT_FALSE(other_channel.available);

    http->response.body = Manifest("0.2.0", "stable", "SpotSearching-Setup-0.2.0.exe");
    const auto relative = service.CheckForUpdate("https://example.com/releases/latest.json", "stable");
    ASSERT_EQ(relative.status, SPOT_OK);
    EXPECT_TRUE(relative.available);
    EXPECT_EQ(relative.release.installer_url, "https://example.com/releases/SpotSearching-Setup-0.2.0.exe");

    const auto before = http->requests.size();
    const auto insecure = service.CheckForUpdate("http://example.com/latest.json", "stable");
    EXPECT_EQ(insecure.status, SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(http->requests.size(), before);

    http->response = HttpResponse{.status = SPOT_OK, .http_status = 404, .body = {}};
    EXPECT_EQ(service.CheckForUpdate("https://example.com/latest.json", "stable").status, SPOT_ERR_NOT_FOUND);

    http->response = HttpResponse{.status = SPOT_OK, .http_status = 200, .body = "not json"};
    EXPECT_EQ(service.CheckForUpdate("https://example.com/latest.json", "stable").status, SPOT_ERR_PARSE);
}

TEST_F(F28Test, DownloadVerifiesDigestAndReusesCache) {
    auto http = std::make_shared<FakeHttpClient>();
    UpdateService service{http, root_ / "update", "0.1.0"};

    UpdateRelease release;
    release.version = "0.2.0";
    release.installer_url = kInstallerUrl;
    release.sha256 = kAbcSha256;

    const auto first = service.Download(release);
    ASSERT_EQ(first.status, SPOT_OK);
    ASSERT_TRUE(std::filesystem::exists(first.path));
    EXPECT_EQ(std::filesystem::file_size(first.path), 3u);
    EXPECT_EQ(http->requests.size(), 1u);

    const auto cached = service.Download(release);
    ASSERT_EQ(cached.status, SPOT_OK);
    EXPECT_EQ(cached.path, first.path);
    EXPECT_EQ(http->requests.size(), 1u);

    UpdateRelease mismatch = release;
    mismatch.sha256 = std::string(64, '0');
    const auto rejected = service.Download(mismatch);
    EXPECT_EQ(rejected.status, SPOT_ERR_PARSE);
    EXPECT_FALSE(std::filesystem::exists(cached.path));
}

TEST_F(F28Test, DownloadRejectsUnsignedInstallerWhenManifestRequiresSignature) {
    auto http = std::make_shared<FakeHttpClient>();
    UpdateService service{http, root_ / "update", "0.1.0"};
    UpdateRelease release;
    release.version = "0.2.0";
    release.installer_url = kInstallerUrl;
    release.sha256 = kAbcSha256;
    release.signature_required = true;

    const auto result = service.Download(release);
    EXPECT_EQ(result.status, SPOT_ERR_PARSE);
    EXPECT_FALSE(std::filesystem::exists(result.path));
}

TEST_F(F28Test, CachedInstallersListsOnlyOlderVersions) {
    UpdateService service{std::make_shared<FakeHttpClient>(), root_ / "update", "0.2.0"};
    WriteFile("update/cache/SpotSearching-Setup-0.1.0.exe", "old");
    WriteFile("update/cache/SpotSearching-Setup-0.1.1.exe", "older");
    WriteFile("update/cache/SpotSearching-Setup-0.2.0.exe", "current");
    WriteFile("update/cache/SpotSearching-Setup-0.3.0.exe", "newer");
    WriteFile("update/cache/not-an-installer.exe", "junk");

    const auto installers = service.CachedInstallers();
    ASSERT_EQ(installers.size(), 2u);
    EXPECT_EQ(installers[0].version, "0.1.1");
    EXPECT_EQ(installers[1].version, "0.1.0");
}

TEST_F(F28Test, Sha256MatchesKnownVectorAndAuthenticodeRejectsUnsignedFile) {
    const auto path = WriteFile("abc.bin", "abc");
    std::string error;
    const auto digest = spot::platform::Sha256File(path, &error);
    ASSERT_TRUE(digest.has_value()) << error;
    EXPECT_EQ(*digest, kAbcSha256);

    const auto missing = spot::platform::Sha256File(root_ / "missing.bin");
    EXPECT_FALSE(missing.has_value());

    EXPECT_FALSE(spot::platform::VerifyAuthenticode(path, &error));
    EXPECT_FALSE(error.empty());
}

TEST_F(F28Test, DiagnosticsBundleCollectsLogsAndEnvironment) {
    spot::platform::AppPaths paths;
    paths.root = root_;
    paths.config_dir = root_ / "config";
    paths.data_dir = root_ / "data";
    paths.cache_dir = root_ / "cache";
    paths.log_dir = root_ / "logs";
    paths.crash_dir = root_ / "crashes";
    paths.update_dir = root_ / "update";
    WriteFile("logs/spotsearching.log", "log line\n");
    WriteFile("config/settings.json", R"({"theme":"system"})");
    WriteFile("crashes/crash-test.txt", "crash\n");

    const auto bundle = spot::platform::CreateDiagnosticsBundle(paths, "9.9.9");
    ASSERT_EQ(bundle.status, SPOT_OK);
    ASSERT_FALSE(bundle.path.empty());
    EXPECT_TRUE(std::filesystem::exists(bundle.path));
    if (std::filesystem::is_directory(bundle.path)) {
        EXPECT_TRUE(std::filesystem::exists(bundle.path / "environment.txt"));
        EXPECT_TRUE(std::filesystem::exists(bundle.path / "spotsearching.log"));
    } else {
        EXPECT_GT(std::filesystem::file_size(bundle.path), 0u);
    }
}

} // namespace
