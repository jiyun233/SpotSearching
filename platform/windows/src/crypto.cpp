#include "spot/platform/crypto.h"

#include <windows.h>
#include <bcrypt.h>
#include <softpub.h>
#include <wintrust.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace spot::platform {
namespace {

constexpr std::size_t kReadChunkBytes = 64u * 1024u;
constexpr std::size_t kSha256Bytes = 32;

struct AlgorithmHandle {
    BCRYPT_ALG_HANDLE value = nullptr;

    ~AlgorithmHandle() {
        if (value != nullptr) {
            BCryptCloseAlgorithmProvider(value, 0);
        }
    }
};

struct HashHandle {
    BCRYPT_HASH_HANDLE value = nullptr;

    ~HashHandle() {
        if (value != nullptr) {
            BCryptDestroyHash(value);
        }
    }
};

struct FileHandle {
    HANDLE value = INVALID_HANDLE_VALUE;

    ~FileHandle() {
        if (value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
};

std::string ToHex(const unsigned char* bytes, std::size_t size) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    text.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        text.push_back(kDigits[bytes[i] >> 4]);
        text.push_back(kDigits[bytes[i] & 0x0F]);
    }
    return text;
}

void SetError(std::string* error, std::string_view text) {
    if (error != nullptr) {
        *error = text;
    }
}

std::string HexDword(unsigned long value) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    text.reserve(8);
    for (int shift = 28; shift >= 0; shift -= 4) {
        text.push_back(kDigits[(value >> shift) & 0x0F]);
    }
    return text;
}

} // namespace

std::optional<std::string> Sha256File(const std::filesystem::path& path, std::string* error) {
    FileHandle file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE) {
        SetError(error, "无法打开文件");
        return std::nullopt;
    }

    AlgorithmHandle algorithm;
    if (BCryptOpenAlgorithmProvider(&algorithm.value, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        SetError(error, "无法初始化 SHA-256");
        return std::nullopt;
    }

    DWORD object_size = 0;
    DWORD result_size = 0;
    if (BCryptGetProperty(algorithm.value, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&object_size),
                          sizeof(object_size), &result_size, 0) < 0) {
        SetError(error, "无法读取 SHA-256 哈希对象大小");
        return std::nullopt;
    }

    std::string object(object_size, '\0');
    HashHandle hash;
    if (BCryptCreateHash(algorithm.value, &hash.value, reinterpret_cast<PUCHAR>(object.data()), object_size, nullptr, 0,
                         0) < 0) {
        SetError(error, "无法创建 SHA-256 哈希");
        return std::nullopt;
    }

    std::array<unsigned char, kReadChunkBytes> buffer{};
    for (;;) {
        DWORD read = 0;
        if (ReadFile(file.value, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) == FALSE) {
            SetError(error, "读取文件失败");
            return std::nullopt;
        }
        if (read == 0) {
            break;
        }
        if (BCryptHashData(hash.value, buffer.data(), read, 0) < 0) {
            SetError(error, "计算 SHA-256 失败");
            return std::nullopt;
        }
    }

    std::array<unsigned char, kSha256Bytes> digest{};
    if (BCryptFinishHash(hash.value, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) {
        SetError(error, "读取 SHA-256 摘要失败");
        return std::nullopt;
    }
    return ToHex(digest.data(), digest.size());
}

bool VerifyAuthenticode(const std::filesystem::path& path, std::string* error) {
    WINTRUST_FILE_INFO file_info{};
    file_info.cbStruct = sizeof(file_info);
    file_info.pcwszFilePath = path.c_str();

    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file_info;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

    const LONG status = WinVerifyTrust(nullptr, &policy, &data);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &policy, &data);

    if (status == ERROR_SUCCESS) {
        return true;
    }
    SetError(error, "签名校验失败（0x" + HexDword(static_cast<unsigned long>(status)) + "）");
    return false;
}

} // namespace spot::platform
