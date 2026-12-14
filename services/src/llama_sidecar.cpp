#include "spot/services/llama_sidecar.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include "spot/common/log.h"

namespace spot::services {
namespace {

std::string PathToUtf8(const std::filesystem::path& path) {
    const auto utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

std::string StemOf(std::string_view file_name) {
    return PathToUtf8(std::filesystem::path(file_name).stem());
}

bool EqualsIgnoreCase(std::string_view left, std::string_view right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        char a = left[index];
        char b = right[index];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

std::string JoinHostPort(std::string_view host, std::uint16_t port) {
    std::string out(host);
    out += ':';
    out += std::to_string(port);
    return out;
}

} // namespace

const char* SidecarStateName(SidecarState state) noexcept {
    switch (state) {
    case SidecarState::Stopped:
        return "stopped";
    case SidecarState::Starting:
        return "starting";
    case SidecarState::Ready:
        return "ready";
    case SidecarState::Failed:
        return "failed";
    }
    return "unknown";
}

LlamaSidecar::LlamaSidecar(LlamaSidecarOptions options, std::shared_ptr<platform::HttpClient> http,
                           SidecarProcessFactory factory)
    : options_(std::move(options)), http_(std::move(http)), factory_(std::move(factory)) {
    if (!factory_) {
        factory_ = platform::StartChildProcess;
    }
}

LlamaSidecar::~LlamaSidecar() {
    const std::lock_guard operation(operation_mutex_);
    StopLocked();
}

std::vector<ModelInfo> LlamaSidecar::ListModels(const std::filesystem::path& model_dir) {
    std::vector<ModelInfo> models;
    std::error_code error;
    if (model_dir.empty() || !std::filesystem::is_directory(model_dir, error)) {
        return models;
    }

    std::filesystem::directory_iterator iterator(model_dir, error);
    const std::filesystem::directory_iterator end;
    while (!error && iterator != end) {
        const std::filesystem::directory_entry& entry = *iterator;
        std::error_code entry_error;
        if (entry.is_regular_file(entry_error) && !entry_error) {
            const std::filesystem::path& path = entry.path();
            const std::uintmax_t size = entry.file_size(entry_error);
            if (!entry_error && size > 0 && EqualsIgnoreCase(PathToUtf8(path.extension()), ".gguf")) {
                models.push_back(ModelInfo{
                    .name = PathToUtf8(path.filename()), .path = path, .size_bytes = static_cast<std::uint64_t>(size)});
            }
        }
        iterator.increment(error);
    }

    std::sort(models.begin(), models.end(),
              [](const ModelInfo& left, const ModelInfo& right) { return left.name < right.name; });
    return models;
}

spot_status LlamaSidecar::Fail(const std::string& message, spot_status status) {
    const std::lock_guard lock(state_mutex_);
    state_ = SidecarState::Failed;
    last_error_ = message;
    port_ = 0;
    restart_pending_ = false;
    SPOT_LOG_WARN("llama sidecar: %s", message.c_str());
    return status;
}

bool LlamaSidecar::HealthOk() {
    if (http_ == nullptr) {
        return false;
    }

    std::uint16_t port = 0;
    {
        const std::lock_guard lock(state_mutex_);
        port = port_;
    }
    if (port == 0) {
        return false;
    }

    platform::HttpRequest request;
    request.method = "GET";
    request.url = "http://" + JoinHostPort(options_.host, port) + "/health";
    request.timeout = options_.health_timeout;

    const platform::HttpResponse response = http_->Send(request, nullptr);
    return response.status == SPOT_OK && response.http_status >= 200 && response.http_status < 300;
}

spot_status LlamaSidecar::StartLocked(const std::string& model_name, std::chrono::steady_clock::time_point now) {
    {
        const std::lock_guard lock(state_mutex_);
        state_ = SidecarState::Starting;
        last_error_.clear();
    }

    std::error_code error;
    if (options_.server_executable.empty() || !std::filesystem::is_regular_file(options_.server_executable, error)) {
        return Fail("server executable not found", SPOT_ERR_NOT_FOUND);
    }

    const std::vector<ModelInfo> models = ListModels(options_.model_dir);
    const auto match = std::find_if(models.begin(), models.end(), [&model_name](const ModelInfo& info) {
        return EqualsIgnoreCase(info.name, model_name) || EqualsIgnoreCase(StemOf(info.name), model_name);
    });
    if (match == models.end()) {
        return Fail("model not found", SPOT_ERR_NOT_FOUND);
    }

    const std::uint16_t port = options_.port != 0 ? options_.port : platform::PickFreeLoopbackPort();
    if (port == 0) {
        return Fail("no free loopback port", SPOT_ERR_IO);
    }

    platform::ChildProcessOptions process_options;
    process_options.executable = options_.server_executable;
    process_options.working_directory = options_.model_dir;
    process_options.log_file = options_.log_file;
    process_options.arguments.push_back("--model");
    process_options.arguments.push_back(PathToUtf8(match->path));
    process_options.arguments.push_back("--host");
    process_options.arguments.push_back(options_.host);
    process_options.arguments.push_back("--port");
    process_options.arguments.push_back(std::to_string(port));
    if (options_.context_size > 0) {
        process_options.arguments.push_back("--ctx-size");
        process_options.arguments.push_back(std::to_string(options_.context_size));
    }
    if (options_.threads > 0) {
        process_options.arguments.push_back("--threads");
        process_options.arguments.push_back(std::to_string(options_.threads));
    }
    process_options.arguments.insert(process_options.arguments.end(), options_.extra_arguments.begin(),
                                     options_.extra_arguments.end());

    spot_status status = SPOT_ERR_INTERNAL;
    process_.reset();
    process_ = factory_(process_options, status);
    if (process_ == nullptr) {
        return Fail("sidecar process start failed", status == SPOT_OK ? SPOT_ERR_IO : status);
    }
    {
        const std::lock_guard lock(state_mutex_);
        port_ = port;
        model_name_ = match->name;
    }

    const auto deadline = std::chrono::steady_clock::now() + options_.startup_timeout;
    for (;;) {
        if (!process_->Running()) {
            const std::uint32_t code = process_->ExitCode();
            process_.reset();
            return Fail("sidecar exited during startup, code=" + std::to_string(code), SPOT_ERR_IO);
        }
        if (HealthOk()) {
            const std::lock_guard lock(state_mutex_);
            state_ = SidecarState::Ready;
            last_error_.clear();
            last_use_ = now;
            return SPOT_OK;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            process_->Kill();
            process_.reset();
            return Fail("sidecar health check timeout", SPOT_ERR_IO);
        }
        std::this_thread::sleep_for(std::max(options_.health_interval, std::chrono::milliseconds{1}));
    }
}

void LlamaSidecar::StopLocked() {
    if (process_ != nullptr) {
        process_->Kill();
        process_->Wait(std::chrono::seconds{5});
        process_.reset();
    }
    const std::lock_guard lock(state_mutex_);
    state_ = SidecarState::Stopped;
    port_ = 0;
    restart_pending_ = false;
}

spot_status LlamaSidecar::EnsureStarted(std::string_view model_name) {
    const std::lock_guard operation(operation_mutex_);
    const auto now = std::chrono::steady_clock::now();

    SidecarState state = SidecarState::Stopped;
    std::string current_model;
    {
        const std::lock_guard lock(state_mutex_);
        state = state_;
        current_model = model_name_;
    }

    if (state == SidecarState::Ready && process_ != nullptr && process_->Running() && current_model == model_name) {
        const std::lock_guard lock(state_mutex_);
        last_use_ = now;
        return SPOT_OK;
    }

    {
        /* 用户显式启动：重置自动重启计数。 */
        const std::lock_guard lock(state_mutex_);
        restarts_ = 0;
        restart_pending_ = false;
    }
    return StartLocked(std::string(model_name), now);
}

spot_status LlamaSidecar::Stop() {
    const std::lock_guard operation(operation_mutex_);
    StopLocked();
    return SPOT_OK;
}

void LlamaSidecar::Tick(std::chrono::steady_clock::time_point now) {
    const std::lock_guard operation(operation_mutex_);

    SidecarState state = SidecarState::Stopped;
    std::string model;
    std::chrono::steady_clock::time_point last_use{};
    bool restart_due = false;
    {
        const std::lock_guard lock(state_mutex_);
        state = state_;
        model = model_name_;
        last_use = last_use_;
        if (state_ == SidecarState::Failed && restart_pending_ && now >= next_restart_) {
            restart_pending_ = false;
            ++restarts_;
            restart_due = true;
        }
    }

    if (state == SidecarState::Ready) {
        if (process_ == nullptr || !process_->Running()) {
            const std::uint32_t code = process_ != nullptr ? process_->ExitCode() : 0;
            process_.reset();
            {
                const std::lock_guard lock(state_mutex_);
                state_ = SidecarState::Failed;
                last_error_ = "sidecar exited unexpectedly, code=" + std::to_string(code);
                port_ = 0;
                if (restarts_ < options_.max_restarts) {
                    restart_pending_ = true;
                    next_restart_ = now + options_.restart_backoff;
                }
            }
            SPOT_LOG_WARN("llama sidecar exited unexpectedly, code=%u", static_cast<unsigned>(code));
            return;
        }
        if (options_.idle_timeout.count() > 0 && now - last_use >= options_.idle_timeout) {
            StopLocked();
        }
        return;
    }

    if (restart_due && !model.empty()) {
        StartLocked(model, now);
    }
}

SidecarState LlamaSidecar::State() const noexcept {
    const std::lock_guard lock(state_mutex_);
    return state_;
}

std::string LlamaSidecar::BaseUrl() const {
    const std::lock_guard lock(state_mutex_);
    if (state_ != SidecarState::Ready || port_ == 0) {
        return {};
    }
    return "http://" + JoinHostPort(options_.host, port_) + "/v1";
}

std::string LlamaSidecar::ModelName() const {
    const std::lock_guard lock(state_mutex_);
    return model_name_;
}

std::string LlamaSidecar::LastError() const {
    const std::lock_guard lock(state_mutex_);
    return last_error_;
}

std::uint32_t LlamaSidecar::RestartCount() const noexcept {
    const std::lock_guard lock(state_mutex_);
    return restarts_;
}

} // namespace spot::services
