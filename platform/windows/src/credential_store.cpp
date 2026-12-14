#include "spot/platform/credential_store.h"

#include <windows.h>
#include <wincred.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "spot/platform/utf.h"

namespace spot::platform {
namespace {

constexpr std::string_view kTargetPrefix = "SpotSearching/";

bool IsValidTarget(std::string_view target) noexcept {
    return target.size() > kTargetPrefix.size() && target.starts_with(kTargetPrefix) &&
           target.find('\0') == std::string_view::npos;
}

spot_status FromWin32Error(DWORD error) noexcept {
    switch (error) {
    case ERROR_NOT_FOUND:
        return SPOT_ERR_NOT_FOUND;
    case ERROR_INVALID_PARAMETER:
    case ERROR_BAD_USERNAME:
        return SPOT_ERR_INVALID_ARGUMENT;
    default:
        return SPOT_ERR_IO;
    }
}

class WindowsCredentialStore final : public CredentialStore {
  public:
    spot_status Write(const Credential& credential) override {
        const std::size_t max_blob = static_cast<std::size_t>(CRED_MAX_CREDENTIAL_BLOB_SIZE);
        if (!IsValidTarget(credential.target) || credential.secret.size() > max_blob) {
            return SPOT_ERR_INVALID_ARGUMENT;
        }

        const std::wstring target = FromUtf8(credential.target);
        const std::wstring user = FromUtf8(credential.user);
        if (target.empty()) {
            return SPOT_ERR_INVALID_ARGUMENT;
        }

        CREDENTIALW raw{};
        raw.Type = CRED_TYPE_GENERIC;
        raw.TargetName = const_cast<LPWSTR>(target.c_str());
        raw.CredentialBlobSize = static_cast<DWORD>(credential.secret.size());
        raw.CredentialBlob = const_cast<LPBYTE>(reinterpret_cast<const BYTE*>(credential.secret.data()));
        raw.Persist = CRED_PERSIST_LOCAL_MACHINE;
        raw.UserName = user.empty() ? nullptr : const_cast<LPWSTR>(user.c_str());

        return CredWriteW(&raw, 0) != FALSE ? SPOT_OK : FromWin32Error(GetLastError());
    }

    spot_status Read(std::string_view target, Credential& out) override {
        if (!IsValidTarget(target)) {
            return SPOT_ERR_INVALID_ARGUMENT;
        }

        const std::wstring wide_target = FromUtf8(target);
        if (wide_target.empty()) {
            return SPOT_ERR_INVALID_ARGUMENT;
        }

        PCREDENTIALW raw = nullptr;
        if (CredReadW(wide_target.c_str(), CRED_TYPE_GENERIC, 0, &raw) == FALSE || raw == nullptr) {
            return FromWin32Error(GetLastError());
        }

        Credential credential;
        credential.target = target;
        if (raw->UserName != nullptr) {
            credential.user = ToUtf8(raw->UserName);
        }
        if (raw->CredentialBlob != nullptr && raw->CredentialBlobSize > 0) {
            credential.secret.assign(reinterpret_cast<const char*>(raw->CredentialBlob), raw->CredentialBlobSize);
        }
        CredFree(reinterpret_cast<PVOID>(raw));

        out = std::move(credential);
        return SPOT_OK;
    }

    spot_status Delete(std::string_view target) override {
        if (!IsValidTarget(target)) {
            return SPOT_ERR_INVALID_ARGUMENT;
        }

        const std::wstring wide_target = FromUtf8(target);
        if (wide_target.empty()) {
            return SPOT_ERR_INVALID_ARGUMENT;
        }

        return CredDeleteW(wide_target.c_str(), CRED_TYPE_GENERIC, 0) != FALSE ? SPOT_OK
                                                                               : FromWin32Error(GetLastError());
    }
};

} // namespace

std::unique_ptr<CredentialStore> MakeWindowsCredentialStore() {
    return std::make_unique<WindowsCredentialStore>();
}

} // namespace spot::platform
