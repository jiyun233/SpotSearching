#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "spot/common/status.h"

/*
 * 子进程只用于可选扩展（llama.cpp sidecar）。约束：
 *   - 主进程不链接被托管的库，子进程崩溃不得影响主进程；
 *   - 析构时终止子进程，避免留下孤儿进程；
 *   - 参数一律 UTF-8，路径直接用宽字符 API，不经过 ANSI 代码页。
 */
namespace spot::platform {

struct ChildProcessOptions {
    std::filesystem::path executable;
    std::vector<std::string> arguments;      /* UTF-8，不含 argv[0] */
    std::filesystem::path working_directory; /* 空 = 继承当前目录 */
    std::filesystem::path log_file;          /* 空 = 丢弃 stdout/stderr；非空则追加写入 */
};

class ChildProcess {
  public:
    virtual ~ChildProcess() = default;

    virtual bool Running() const noexcept = 0;

    /* 仍在运行时返回 259（STILL_ACTIVE）。 */
    virtual std::uint32_t ExitCode() const noexcept = 0;

    virtual void Kill() noexcept = 0;

    /* true 表示进程已退出。 */
    virtual bool Wait(std::chrono::milliseconds timeout) = 0;
};

/* 启动失败返回 nullptr，并通过 status 输出原因（NOT_FOUND / IO / INVALID_ARGUMENT）。 */
std::unique_ptr<ChildProcess> StartChildProcess(const ChildProcessOptions& options, spot_status& status);

/* 启动后立即脱离调用方的进程（安装器等）：不等待、不在析构时终止。 */
bool StartDetachedProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                          std::string* error = nullptr);

/* 绑定 127.0.0.1:0 取一个空闲端口后立即释放；失败返回 0。端口在释放后可能被抢占。 */
std::uint16_t PickFreeLoopbackPort();

} // namespace spot::platform
