#pragma once

#include <filesystem>
#include <optional>
#include <string>

/*
 * 发布包完整性校验：
 *   - Sha256File 用于比对更新清单里的哈希（清单本身必须经 HTTPS 获取）；
 *   - VerifyAuthenticode 在清单要求签名时校验安装包的代码签名链。
 * 两者都只在后台线程调用，失败通过返回值/error 表达，不抛异常。
 */
namespace spot::platform {

/* 返回小写十六进制摘要；读取失败返回 std::nullopt。 */
std::optional<std::string> Sha256File(const std::filesystem::path& path, std::string* error = nullptr);

/* 校验 Authenticode 签名与证书链（不联网吊销检查）。 */
bool VerifyAuthenticode(const std::filesystem::path& path, std::string* error = nullptr);

} // namespace spot::platform
