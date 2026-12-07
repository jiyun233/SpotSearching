#include "spot/platform/shell.h"

#include <windows.h>

#include <shellapi.h>

namespace spot::platform {

bool OpenWithShell(const std::filesystem::path& target) {
    if (target.empty()) {
        return false;
    }
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<std::intptr_t>(result) > 32;
}

} // namespace spot::platform
