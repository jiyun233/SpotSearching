#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/status.h"
#include "spot/platform/child_process.h"
#include "spot/platform/http_client.h"

/*
 * llama.cpp sidecar（F24）。硬约束：
 *   - 主进程不链接 llama.cpp，推理只在子进程（llama-server）里发生；
 *   - 通信协议：HTTP/1.1 + OpenAI 兼容端点，仅监听回环地址；
 *   - 生命周期：首次使用按需启动 -> 空闲超时卸载 -> 崩溃后回收并按退避自动重启；
 *   - 加载状态与错误只暴露固定 ASCII 标记与诊断字符串，不含本地化文案。
 */
namespace spot::services {

enum class SidecarState {
    Stopped,
    Starting,
    Ready,
    Failed,
};

const char* SidecarStateName(SidecarState state) noexcept;

struct ModelInfo {
    std::string name; /* 文件名，含扩展名 */
    std::filesystem::path path;
    std::uint64_t size_bytes = 0;
};

struct LlamaSidecarOptions {
    std::filesystem::path server_executable; /* llama-server.exe */
    std::filesystem::path model_dir;         /* AppPaths::model_dir */
    std::filesystem::path log_file;          /* 子进程 stdout/stderr 追加写入 */
    std::string host = "127.0.0.1";
    std::uint16_t port = 0; /* 0 = 启动前挑一个空闲回环端口 */
    std::uint32_t context_size = 4096;
    std::uint32_t threads = 0; /* 0 = 不传 --threads */
    std::vector<std::string> extra_arguments;
    std::chrono::milliseconds startup_timeout{90000};
    std::chrono::milliseconds health_interval{250};
    std::chrono::milliseconds health_timeout{2000};
    std::chrono::milliseconds idle_timeout{300000}; /* 0 = 不卸载 */
    std::uint32_t max_restarts = 2;                 /* 崩溃后的自动重启次数上限 */
    std::chrono::milliseconds restart_backoff{1000};
};

using SidecarProcessFactory =
    std::function<std::unique_ptr<platform::ChildProcess>(const platform::ChildProcessOptions&, spot_status&)>;

class LlamaSidecar {
  public:
    LlamaSidecar(LlamaSidecarOptions options, std::shared_ptr<platform::HttpClient> http,
                 SidecarProcessFactory factory = platform::StartChildProcess);
    ~LlamaSidecar();

    LlamaSidecar(const LlamaSidecar&) = delete;
    LlamaSidecar& operator=(const LlamaSidecar&) = delete;

    /* 列出模型目录中的 .gguf 文件；零字节、非普通文件与不可读项被跳过。 */
    static std::vector<ModelInfo> ListModels(const std::filesystem::path& model_dir);

    /* 按需启动并等待 /health 就绪；已就绪且模型未变时只刷新最近使用时间。 */
    spot_status EnsureStarted(std::string_view model_name);

    spot_status Stop();

    /* 崩溃检测与空闲卸载；由调用方周期性调用，本类不创建线程。 */
    void Tick(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    SidecarState State() const noexcept;
    std::string BaseUrl() const; /* 就绪时为 http://host:port/v1，否则为空 */
    std::string ModelName() const;
    std::string LastError() const;
    std::uint32_t RestartCount() const noexcept;

  private:
    spot_status StartLocked(const std::string& model_name, std::chrono::steady_clock::time_point now);
    void StopLocked();
    spot_status Fail(const std::string& message, spot_status status);
    bool HealthOk();

    mutable std::mutex operation_mutex_; /* 串行化启动/停止/巡检 */
    mutable std::mutex state_mutex_;     /* 保护下面这组可读状态 */

    LlamaSidecarOptions options_;
    std::shared_ptr<platform::HttpClient> http_;
    SidecarProcessFactory factory_;
    std::unique_ptr<platform::ChildProcess> process_; /* 仅在 operation_mutex_ 下访问 */

    SidecarState state_ = SidecarState::Stopped;
    std::string model_name_;
    std::string last_error_;
    std::uint16_t port_ = 0;
    std::uint32_t restarts_ = 0;
    std::chrono::steady_clock::time_point last_use_{};
    bool restart_pending_ = false;
    std::chrono::steady_clock::time_point next_restart_{};
};

} // namespace spot::services
