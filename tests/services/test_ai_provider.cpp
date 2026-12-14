#include <gtest/gtest.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "spot/platform/child_process.h"
#include "spot/platform/credential_store.h"
#include "spot/platform/http_client.h"
#include "spot/services/ai_provider.h"
#include "spot/services/ai_service.h"
#include "spot/services/llama_sidecar.h"
#include "spot/services/openai_provider.h"

namespace {

using spot::interop::CancelSource;
using spot::platform::ChildProcess;
using spot::platform::ChildProcessOptions;
using spot::platform::Credential;
using spot::platform::HttpClient;
using spot::platform::HttpRequest;
using spot::platform::HttpResponse;
using spot::services::AiCapability;
using spot::services::AiChatRequest;
using spot::services::AiChatResult;
using spot::services::AiEmbeddingRequest;
using spot::services::AiEmbeddingResult;
using spot::services::AiMessage;
using spot::services::AiProvider;
using spot::services::AiProviderRegistry;
using spot::services::AiService;
using spot::services::LlamaSidecar;
using spot::services::LlamaSidecarOptions;
using spot::services::ModelInfo;
using spot::services::OpenAiCompatibleProvider;
using spot::services::OpenAiProviderOptions;
using spot::services::SidecarState;

/* ------------------------------------------------------------------ 测试替身 */

struct ScriptedResponse {
    spot_status status = SPOT_OK;
    int http_status = 200;
    std::string body;
};

class FakeHttpClient final : public HttpClient {
  public:
    HttpResponse Send(const HttpRequest& request, const CancelSource* cancel) override {
        requests.push_back(request);
        if (cancel != nullptr && cancel->cancelled()) {
            return HttpResponse{.status = SPOT_ERR_CANCELLED, .http_status = 0, .body = {}};
        }
        if (handler) {
            return handler(request);
        }
        if (!script.empty()) {
            const ScriptedResponse next = script.front();
            script.erase(script.begin());
            return HttpResponse{.status = next.status, .http_status = next.http_status, .body = next.body};
        }
        return HttpResponse{.status = default_response.status,
                            .http_status = default_response.http_status,
                            .body = default_response.body};
    }

    std::vector<HttpRequest> requests;
    std::vector<ScriptedResponse> script;
    ScriptedResponse default_response;
    std::function<HttpResponse(const HttpRequest&)> handler;
};

class FakeCredentialStore final : public spot::platform::CredentialStore {
  public:
    spot_status Write(const Credential& credential) override {
        items[credential.target] = credential;
        return SPOT_OK;
    }

    spot_status Read(std::string_view target, Credential& out) override {
        const auto it = items.find(std::string(target));
        if (it == items.end()) {
            return SPOT_ERR_NOT_FOUND;
        }
        out = it->second;
        return SPOT_OK;
    }

    spot_status Delete(std::string_view target) override {
        return items.erase(std::string(target)) > 0 ? SPOT_OK : SPOT_ERR_NOT_FOUND;
    }

    std::map<std::string, Credential> items;
};

class FakeProcess final : public ChildProcess {
  public:
    bool Running() const noexcept override {
        return running.load();
    }

    std::uint32_t ExitCode() const noexcept override {
        return running.load() ? 259u : exit_code.load();
    }

    void Kill() noexcept override {
        ++kills;
        if (running.exchange(false)) {
            exit_code = 1;
        }
    }

    bool Wait(std::chrono::milliseconds) override {
        return !running.load();
    }

    std::atomic<bool> running{true};
    std::atomic<std::uint32_t> exit_code{0};
    std::atomic<int> kills{0};
};

/* sidecar 持有包装器的所有权，测试保留共享状态。 */
class ProcessHandle final : public ChildProcess {
  public:
    explicit ProcessHandle(std::shared_ptr<FakeProcess> inner) : inner_(std::move(inner)) {}

    bool Running() const noexcept override {
        return inner_->Running();
    }
    std::uint32_t ExitCode() const noexcept override {
        return inner_->ExitCode();
    }
    void Kill() noexcept override {
        inner_->Kill();
    }
    bool Wait(std::chrono::milliseconds timeout) override {
        return inner_->Wait(timeout);
    }

  private:
    std::shared_ptr<FakeProcess> inner_;
};

struct ProcessFactoryState {
    std::vector<std::shared_ptr<FakeProcess>> created;
    std::vector<ChildProcessOptions> options;
    bool fail = false;
    bool start_dead = false;

    std::unique_ptr<ChildProcess> operator()(const ChildProcessOptions& process_options, spot_status& status) {
        options.push_back(process_options);
        if (fail) {
            status = SPOT_ERR_NOT_FOUND;
            return nullptr;
        }
        status = SPOT_OK;
        auto process = std::make_shared<FakeProcess>();
        if (start_dead) {
            process->running.store(false);
            process->exit_code.store(3);
        }
        created.push_back(process);
        return std::make_unique<ProcessHandle>(process);
    }
};

class ThrowingProvider final : public AiProvider {
  public:
    std::string_view Id() const noexcept override {
        return "throwing";
    }

    std::uint32_t Capabilities() const noexcept override {
        return spot::services::ToMask(AiCapability::Chat);
    }

    AiChatResult Chat(const AiChatRequest&, const CancelSource&) override {
        throw std::runtime_error("provider exploded");
    }
};

class StaticProvider final : public AiProvider {
  public:
    explicit StaticProvider(std::string id) : id_(std::move(id)) {}

    std::string_view Id() const noexcept override {
        return id_;
    }

    std::uint32_t Capabilities() const noexcept override {
        return spot::services::ToMask(AiCapability::Chat);
    }

    AiChatResult Chat(const AiChatRequest& request, const CancelSource&) override {
        return AiChatResult{.status = SPOT_OK, .text = "echo:" + request.messages.back().content, .finish_reason = {}};
    }

  private:
    std::string id_;
};

std::string ChatBody(std::string_view content) {
    return std::string(R"({"choices":[{"message":{"role":"assistant","content":")") + std::string(content) +
           R"("},"finish_reason":"stop"}]})";
}

OpenAiProviderOptions LocalOptions() {
    OpenAiProviderOptions options;
    options.id = "llama-cpp";
    options.base_url = "http://127.0.0.1:8080/v1/";
    options.model = "local-model";
    options.max_retries = 2;
    options.retry_backoff = std::chrono::milliseconds{1};
    return options;
}

AiChatRequest ChatRequest() {
    AiChatRequest request;
    request.messages.push_back(AiMessage{.role = "user", .content = "hello"});
    return request;
}

/* ------------------------------------------------------------------ 注册表 */

TEST(AiProviderRegistry, FindsByIdAndClears) {
    AiProviderRegistry registry;
    EXPECT_TRUE(registry.empty());
    EXPECT_EQ(registry.Find("missing"), nullptr);

    registry.Register(std::make_unique<StaticProvider>("alpha"));
    registry.Register(std::make_unique<StaticProvider>("beta"));
    registry.Register(nullptr);

    EXPECT_EQ(registry.size(), 2u);
    EXPECT_NE(registry.Find("beta"), nullptr);
    EXPECT_EQ(registry.Find("gamma"), nullptr);
    EXPECT_EQ(registry.Ids().size(), 2u);

    registry.Clear();
    EXPECT_TRUE(registry.empty());
    EXPECT_EQ(registry.Find("alpha"), nullptr);
}

/* ------------------------------------------------------------------ OpenAI 兼容 Provider */

TEST(OpenAiProvider, SendsOpenAiCompatibleChatRequest) {
    auto http = std::make_shared<FakeHttpClient>();
    auto credentials = std::make_shared<FakeCredentialStore>();
    credentials->items["SpotSearching/ai/openai"] =
        Credential{.target = "SpotSearching/ai/openai", .user = "me", .secret = "sk-test"};

    OpenAiProviderOptions options = LocalOptions();
    options.id = "openai-compatible";
    options.base_url = "https://api.example.com/v1";
    options.credential_target = "SpotSearching/ai/openai";
    options.timeout = std::chrono::milliseconds{1234};
    http->default_response.body = ChatBody("hi there");

    OpenAiCompatibleProvider provider(options, http, credentials);
    CancelSource cancel;
    const AiChatResult result = provider.Chat(ChatRequest(), cancel);

    ASSERT_EQ(result.status, SPOT_OK);
    EXPECT_EQ(result.text, "hi there");
    EXPECT_EQ(result.finish_reason, "stop");
    ASSERT_EQ(http->requests.size(), 1u);

    const HttpRequest& sent = http->requests.front();
    EXPECT_EQ(sent.method, "POST");
    EXPECT_EQ(sent.url, "https://api.example.com/v1/chat/completions");
    EXPECT_EQ(sent.timeout, std::chrono::milliseconds{1234});
    EXPECT_NE(sent.body.find("\"model\":\"local-model\""), std::string::npos);
    EXPECT_NE(sent.body.find("\"role\":\"user\""), std::string::npos);

    bool has_authorization = false;
    for (const auto& [name, value] : sent.headers) {
        if (name == "Authorization") {
            has_authorization = true;
            EXPECT_EQ(value, "Bearer sk-test");
        }
    }
    EXPECT_TRUE(has_authorization);
}

TEST(OpenAiProvider, OmitsAuthorizationForLocalSidecar) {
    auto http = std::make_shared<FakeHttpClient>();
    http->default_response.body = ChatBody("ok");
    OpenAiCompatibleProvider provider(LocalOptions(), http, nullptr);

    CancelSource cancel;
    ASSERT_EQ(provider.Chat(ChatRequest(), cancel).status, SPOT_OK);
    for (const auto& [name, value] : http->requests.front().headers) {
        EXPECT_NE(name, "Authorization");
    }
}

TEST(OpenAiProvider, RequiresCredentialWhenTargetIsConfigured) {
    auto http = std::make_shared<FakeHttpClient>();
    auto credentials = std::make_shared<FakeCredentialStore>();
    OpenAiProviderOptions options = LocalOptions();
    options.credential_target = "SpotSearching/ai/openai";

    OpenAiCompatibleProvider provider(options, http, credentials);
    CancelSource cancel;
    EXPECT_EQ(provider.Chat(ChatRequest(), cancel).status, SPOT_ERR_NOT_FOUND);
    EXPECT_TRUE(http->requests.empty());
}

TEST(OpenAiProvider, RetriesRetryableFailuresAndStopsAtLimit) {
    auto http = std::make_shared<FakeHttpClient>();
    http->script.push_back(ScriptedResponse{SPOT_OK, 500, ""});
    http->script.push_back(ScriptedResponse{SPOT_OK, 200, ChatBody("recovered")});
    OpenAiCompatibleProvider provider(LocalOptions(), http, nullptr);

    CancelSource cancel;
    const AiChatResult result = provider.Chat(ChatRequest(), cancel);
    EXPECT_EQ(result.status, SPOT_OK);
    EXPECT_EQ(result.text, "recovered");
    EXPECT_EQ(http->requests.size(), 2u);

    auto failing = std::make_shared<FakeHttpClient>();
    failing->default_response = ScriptedResponse{SPOT_OK, 503, ""};
    OpenAiCompatibleProvider limited(LocalOptions(), failing, nullptr);
    EXPECT_EQ(limited.Chat(ChatRequest(), cancel).status, SPOT_ERR_IO);
    EXPECT_EQ(failing->requests.size(), 3u);
}

TEST(OpenAiProvider, RetriesTransportErrorsButNotRejectedRequests) {
    auto http = std::make_shared<FakeHttpClient>();
    http->script.push_back(ScriptedResponse{SPOT_ERR_IO, 0, ""});
    http->script.push_back(ScriptedResponse{SPOT_OK, 200, ChatBody("ok")});
    OpenAiCompatibleProvider provider(LocalOptions(), http, nullptr);
    CancelSource cancel;
    EXPECT_EQ(provider.Chat(ChatRequest(), cancel).status, SPOT_OK);
    EXPECT_EQ(http->requests.size(), 2u);

    auto rejected = std::make_shared<FakeHttpClient>();
    rejected->default_response = ScriptedResponse{SPOT_OK, 401, ""};
    OpenAiCompatibleProvider auth_provider(LocalOptions(), rejected, nullptr);
    EXPECT_EQ(auth_provider.Chat(ChatRequest(), cancel).status, SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(rejected->requests.size(), 1u);

    auto missing = std::make_shared<FakeHttpClient>();
    missing->default_response = ScriptedResponse{SPOT_OK, 404, ""};
    OpenAiCompatibleProvider model_provider(LocalOptions(), missing, nullptr);
    EXPECT_EQ(model_provider.Chat(ChatRequest(), cancel).status, SPOT_ERR_NOT_FOUND);
    EXPECT_EQ(missing->requests.size(), 1u);
}

TEST(OpenAiProvider, HonoursCancelBeforeAndDuringRetry) {
    auto http = std::make_shared<FakeHttpClient>();
    OpenAiCompatibleProvider provider(LocalOptions(), http, nullptr);

    CancelSource cancelled;
    cancelled.cancel();
    EXPECT_EQ(provider.Chat(ChatRequest(), cancelled).status, SPOT_ERR_CANCELLED);
    EXPECT_TRUE(http->requests.empty());

    auto retrying = std::make_shared<FakeHttpClient>();
    retrying->default_response = ScriptedResponse{SPOT_OK, 500, ""};
    OpenAiProviderOptions options = LocalOptions();
    options.retry_backoff = std::chrono::milliseconds{5000};
    OpenAiCompatibleProvider slow_provider(options, retrying, nullptr);

    CancelSource cancel;
    std::future<spot_status> pending = std::async(
        std::launch::async, [&slow_provider, &cancel] { return slow_provider.Chat(ChatRequest(), cancel).status; });
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    cancel.cancel();
    EXPECT_EQ(pending.wait_for(std::chrono::seconds{5}), std::future_status::ready);
    EXPECT_EQ(pending.get(), SPOT_ERR_CANCELLED);
}

TEST(OpenAiProvider, RejectsInvalidRequestsWithoutSending) {
    auto http = std::make_shared<FakeHttpClient>();
    OpenAiCompatibleProvider provider(LocalOptions(), http, nullptr);
    CancelSource cancel;

    AiChatRequest empty;
    EXPECT_EQ(provider.Chat(empty, cancel).status, SPOT_ERR_INVALID_ARGUMENT);

    OpenAiProviderOptions no_model = LocalOptions();
    no_model.model.clear();
    OpenAiCompatibleProvider model_less(no_model, http, nullptr);
    EXPECT_EQ(model_less.Chat(ChatRequest(), cancel).status, SPOT_ERR_INVALID_ARGUMENT);

    AiEmbeddingRequest no_inputs;
    EXPECT_EQ(provider.Embed(no_inputs, cancel).status, SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_TRUE(http->requests.empty());
}

TEST(OpenAiProvider, DeclaresCapabilitiesPerItem) {
    auto http = std::make_shared<FakeHttpClient>();
    OpenAiProviderOptions options = LocalOptions();
    options.capabilities = spot::services::ToMask(AiCapability::Chat);
    OpenAiCompatibleProvider provider(options, http, nullptr);

    EXPECT_TRUE(provider.Supports(AiCapability::Chat));
    EXPECT_FALSE(provider.Supports(AiCapability::Embedding));
    EXPECT_FALSE(provider.Supports(AiCapability::Reranking));

    CancelSource cancel;
    AiEmbeddingRequest request;
    request.inputs.push_back("text");
    EXPECT_EQ(provider.Embed(request, cancel).status, SPOT_ERR_UNSUPPORTED);
    EXPECT_TRUE(http->requests.empty());
}

TEST(OpenAiProvider, ReturnsEmbeddingsInIndexOrder) {
    auto http = std::make_shared<FakeHttpClient>();
    http->default_response.body = R"({"data":[{"index":1,"embedding":[3,4]},{"index":0,"embedding":[1,2]}]})";
    OpenAiCompatibleProvider provider(LocalOptions(), http, nullptr);

    AiEmbeddingRequest request;
    request.inputs.push_back("first");
    request.inputs.push_back("second");

    CancelSource cancel;
    const AiEmbeddingResult result = provider.Embed(request, cancel);
    ASSERT_EQ(result.status, SPOT_OK);
    ASSERT_EQ(result.vectors.size(), 2u);
    EXPECT_EQ(result.vectors[0], (std::vector<float>{1.0f, 2.0f}));
    EXPECT_EQ(result.vectors[1], (std::vector<float>{3.0f, 4.0f}));
    EXPECT_EQ(http->requests.front().url, "http://127.0.0.1:8080/v1/embeddings");
}

TEST(OpenAiProvider, RejectsMalformedResponses) {
    auto http = std::make_shared<FakeHttpClient>();
    http->default_response.body = "not json";
    OpenAiCompatibleProvider provider(LocalOptions(), http, nullptr);
    CancelSource cancel;
    EXPECT_EQ(provider.Chat(ChatRequest(), cancel).status, SPOT_ERR_PARSE);

    AiChatResult result;
    EXPECT_EQ(spot::services::ParseChatResponse(R"({"choices":[]})", result), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseChatResponse(R"({"choices":[{"message":{}}]})", result), SPOT_ERR_PARSE);

    AiEmbeddingResult embeddings;
    EXPECT_EQ(spot::services::ParseEmbeddingResponse(R"({"data":[{"embedding":[1,"x"]}]})", embeddings),
              SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseEmbeddingResponse(R"({"data":{}})", embeddings), SPOT_ERR_PARSE);
}

TEST(OpenAiProvider, BuildsEscapedRequestBodies) {
    AiChatRequest request = ChatRequest();
    request.model = "local-model";
    request.messages.back().content = "say \"hi\"\n";
    request.max_tokens = 64;
    request.temperature = 0.5;

    const std::string body = spot::services::BuildChatRequestBody(request);
    EXPECT_NE(body.find("\"model\":\"local-model\""), std::string::npos);
    EXPECT_NE(body.find("\\\"hi\\\""), std::string::npos);
    EXPECT_NE(body.find("\\n"), std::string::npos);
    EXPECT_NE(body.find("\"max_tokens\":64"), std::string::npos);
    EXPECT_NE(body.find("\"temperature\":0.5"), std::string::npos);

    AiEmbeddingRequest embedding;
    embedding.model = "embed-model";
    embedding.inputs.push_back("a");
    embedding.inputs.push_back("b");
    const std::string embedding_body = spot::services::BuildEmbeddingRequestBody(embedding);
    EXPECT_NE(embedding_body.find("\"input\":[\"a\",\"b\"]"), std::string::npos);
}

/* ------------------------------------------------------------------ AiService */

TEST(AiServiceTest, IsDisabledWithoutProviders) {
    AiService service;
    EXPECT_FALSE(service.enabled());
    EXPECT_EQ(service.Active(), nullptr);

    CancelSource cancel;
    EXPECT_EQ(service.Chat(ChatRequest(), cancel).status, SPOT_ERR_UNSUPPORTED);
    EXPECT_EQ(service.SubmitChat(ChatRequest(), cancel, [](AiChatResult) {}), SPOT_ERR_UNSUPPORTED);
}

TEST(AiServiceTest, IsolatesProviderExceptions) {
    AiService service;
    service.Register(std::make_unique<ThrowingProvider>());
    EXPECT_TRUE(service.enabled());

    CancelSource cancel;
    const AiChatResult result = service.Chat(ChatRequest(), cancel);
    EXPECT_EQ(result.status, SPOT_ERR_INTERNAL);
    EXPECT_TRUE(result.text.empty());

    AiEmbeddingRequest embedding;
    embedding.inputs.push_back("x");
    EXPECT_EQ(service.Embed(embedding, cancel).status, SPOT_ERR_UNSUPPORTED);
}

TEST(AiServiceTest, SelectsActiveProviderAndRunsAsyncTasks) {
    AiService service;
    service.Register(std::make_unique<StaticProvider>("alpha"));
    service.Register(std::make_unique<StaticProvider>("beta"));

    EXPECT_EQ(service.SetActive("beta"), SPOT_OK);
    EXPECT_EQ(service.SetActive("missing"), SPOT_ERR_NOT_FOUND);
    ASSERT_NE(service.Active(), nullptr);
    EXPECT_EQ(service.Active()->Id(), std::string_view{"beta"});
    EXPECT_EQ(service.Ids().size(), 2u);

    std::promise<AiChatResult> done;
    std::future<AiChatResult> ready = done.get_future();
    CancelSource cancel;
    ASSERT_EQ(
        service.SubmitChat(ChatRequest(), cancel, [&done](AiChatResult result) { done.set_value(std::move(result)); }),
        SPOT_OK);

    ASSERT_EQ(ready.wait_for(std::chrono::seconds{5}), std::future_status::ready);
    EXPECT_EQ(ready.get().text, "echo:hello");
}

/* ------------------------------------------------------------------ sidecar */

class SidecarTest : public testing::Test {
  protected:
    void SetUp() override {
        root = std::filesystem::temp_directory_path() /
               (L"spot_sidecar_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(counter++));
        std::filesystem::create_directories(root / L"models");

        std::ofstream executable(root / L"llama-server.exe", std::ios::binary);
        executable << "stub";
        executable.close();

        WriteModel(L"alpha.gguf", 16);
    }

    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    void WriteModel(const std::wstring& name, std::size_t bytes) const {
        std::ofstream file(root / L"models" / name, std::ios::binary);
        file << std::string(bytes, 'x');
    }

    LlamaSidecarOptions Options() const {
        LlamaSidecarOptions options;
        options.server_executable = root / L"llama-server.exe";
        options.model_dir = root / L"models";
        options.log_file = root / L"sidecar.log";
        options.port = 18080;
        options.startup_timeout = std::chrono::milliseconds{2000};
        options.health_interval = std::chrono::milliseconds{1};
        options.health_timeout = std::chrono::milliseconds{100};
        options.idle_timeout = std::chrono::milliseconds{0};
        options.max_restarts = 2;
        options.restart_backoff = std::chrono::milliseconds{10};
        return options;
    }

    static std::shared_ptr<FakeHttpClient> HealthyClient() {
        auto http = std::make_shared<FakeHttpClient>();
        http->handler = [](const HttpRequest& request) {
            const bool health = request.url.find("/health") != std::string::npos;
            return HttpResponse{.status = SPOT_OK, .http_status = health ? 200 : 404, .body = {}};
        };
        return http;
    }

    std::filesystem::path root;
    static inline int counter = 0;
};

TEST_F(SidecarTest, ListsOnlyUsableGgufModels) {
    WriteModel(L"beta.GGUF", 8);
    WriteModel(L"empty.gguf", 0);
    WriteModel(L"notes.txt", 4);

    const std::vector<ModelInfo> models = LlamaSidecar::ListModels(root / L"models");
    ASSERT_EQ(models.size(), 2u);
    EXPECT_EQ(models[0].name, "alpha.gguf");
    EXPECT_EQ(models[1].name, "beta.GGUF");
    EXPECT_EQ(models[0].size_bytes, 16u);
    EXPECT_TRUE(LlamaSidecar::ListModels(root / L"missing").empty());
}

TEST_F(SidecarTest, StartsOnDemandAndReportsReadyState) {
    auto http = HealthyClient();
    auto factory = std::make_shared<ProcessFactoryState>();
    LlamaSidecar sidecar(Options(), http, [factory](const ChildProcessOptions& options, spot_status& status) {
        return (*factory)(options, status);
    });

    EXPECT_EQ(sidecar.State(), SidecarState::Stopped);
    EXPECT_TRUE(sidecar.BaseUrl().empty());

    ASSERT_EQ(sidecar.EnsureStarted("alpha.gguf"), SPOT_OK);
    EXPECT_EQ(sidecar.State(), SidecarState::Ready);
    EXPECT_EQ(sidecar.BaseUrl(), "http://127.0.0.1:18080/v1");
    EXPECT_EQ(sidecar.ModelName(), "alpha.gguf");
    EXPECT_EQ(sidecar.RestartCount(), 0u);
    EXPECT_TRUE(sidecar.LastError().empty());

    ASSERT_EQ(factory->created.size(), 1u);
    const ChildProcessOptions& launched = factory->options.front();
    EXPECT_EQ(launched.executable, root / L"llama-server.exe");
    ASSERT_FALSE(launched.arguments.empty());
    EXPECT_NE(std::find(launched.arguments.begin(), launched.arguments.end(), "--port"), launched.arguments.end());
    EXPECT_NE(std::find(launched.arguments.begin(), launched.arguments.end(), "18080"), launched.arguments.end());

    /* 已就绪且模型未变时不会重启进程。 */
    EXPECT_EQ(sidecar.EnsureStarted("alpha.gguf"), SPOT_OK);
    EXPECT_EQ(factory->created.size(), 1u);

    EXPECT_EQ(sidecar.Stop(), SPOT_OK);
    EXPECT_EQ(sidecar.State(), SidecarState::Stopped);
    EXPECT_TRUE(sidecar.BaseUrl().empty());
    EXPECT_EQ(factory->created.front()->kills.load(), 1);
}

TEST_F(SidecarTest, FailsWhenModelOrServerIsMissing) {
    auto http = HealthyClient();
    auto factory = std::make_shared<ProcessFactoryState>();
    LlamaSidecar sidecar(Options(), http, [factory](const ChildProcessOptions& options, spot_status& status) {
        return (*factory)(options, status);
    });

    EXPECT_EQ(sidecar.EnsureStarted("missing.gguf"), SPOT_ERR_NOT_FOUND);
    EXPECT_EQ(sidecar.State(), SidecarState::Failed);
    EXPECT_EQ(sidecar.LastError(), "model not found");
    EXPECT_TRUE(factory->created.empty());

    LlamaSidecarOptions no_server = Options();
    no_server.server_executable = root / L"absent.exe";
    LlamaSidecar other(no_server, http, [factory](const ChildProcessOptions& options, spot_status& status) {
        return (*factory)(options, status);
    });
    EXPECT_EQ(other.EnsureStarted("alpha.gguf"), SPOT_ERR_NOT_FOUND);
    EXPECT_EQ(other.State(), SidecarState::Failed);
}

TEST_F(SidecarTest, FailsWhenProcessCannotStart) {
    auto http = std::make_shared<FakeHttpClient>();
    http->handler = [](const HttpRequest&) { return HttpResponse{.status = SPOT_OK, .http_status = 503, .body = {}}; };
    auto factory = std::make_shared<ProcessFactoryState>();
    factory->fail = true;

    LlamaSidecar sidecar(Options(), http, [factory](const ChildProcessOptions& options, spot_status& status) {
        return (*factory)(options, status);
    });
    EXPECT_EQ(sidecar.EnsureStarted("alpha.gguf"), SPOT_ERR_NOT_FOUND);
    EXPECT_EQ(sidecar.State(), SidecarState::Failed);
    EXPECT_EQ(sidecar.LastError(), "sidecar process start failed");
}

TEST_F(SidecarTest, FailsWhenProcessExitsDuringStartup) {
    auto http = std::make_shared<FakeHttpClient>();
    http->handler = [](const HttpRequest&) { return HttpResponse{.status = SPOT_OK, .http_status = 503, .body = {}}; };
    auto factory = std::make_shared<ProcessFactoryState>();
    factory->start_dead = true;

    LlamaSidecar sidecar(Options(), http, [factory](const ChildProcessOptions& options, spot_status& status) {
        return (*factory)(options, status);
    });
    EXPECT_EQ(sidecar.EnsureStarted("alpha.gguf"), SPOT_ERR_IO);
    EXPECT_EQ(sidecar.State(), SidecarState::Failed);
    EXPECT_EQ(sidecar.LastError(), "sidecar exited during startup, code=3");
    EXPECT_TRUE(sidecar.BaseUrl().empty());
}

TEST_F(SidecarTest, TimesOutWhenHealthNeverSucceeds) {
    auto http = std::make_shared<FakeHttpClient>();
    http->handler = [](const HttpRequest&) { return HttpResponse{.status = SPOT_OK, .http_status = 503, .body = {}}; };
    auto factory = std::make_shared<ProcessFactoryState>();

    LlamaSidecarOptions options = Options();
    options.startup_timeout = std::chrono::milliseconds{40};
    LlamaSidecar sidecar(options, http, [factory](const ChildProcessOptions& process_options, spot_status& status) {
        return (*factory)(process_options, status);
    });

    EXPECT_EQ(sidecar.EnsureStarted("alpha.gguf"), SPOT_ERR_IO);
    EXPECT_EQ(sidecar.State(), SidecarState::Failed);
    EXPECT_EQ(sidecar.LastError(), "sidecar health check timeout");
    EXPECT_EQ(factory->created.front()->kills.load(), 1);
}

TEST_F(SidecarTest, DetectsCrashAndRestartsAfterBackoff) {
    auto http = HealthyClient();
    auto factory = std::make_shared<ProcessFactoryState>();
    LlamaSidecar sidecar(Options(), http, [factory](const ChildProcessOptions& options, spot_status& status) {
        return (*factory)(options, status);
    });

    ASSERT_EQ(sidecar.EnsureStarted("alpha.gguf"), SPOT_OK);
    factory->created.front()->running.store(false);

    const auto crash_time = std::chrono::steady_clock::now();
    sidecar.Tick(crash_time);
    EXPECT_EQ(sidecar.State(), SidecarState::Failed);
    EXPECT_TRUE(sidecar.BaseUrl().empty());
    EXPECT_NE(sidecar.LastError().find("exited unexpectedly"), std::string::npos);
    EXPECT_EQ(factory->created.size(), 1u);

    sidecar.Tick(crash_time + std::chrono::milliseconds{5});
    EXPECT_EQ(sidecar.State(), SidecarState::Failed);

    sidecar.Tick(crash_time + std::chrono::milliseconds{50});
    EXPECT_EQ(sidecar.State(), SidecarState::Ready);
    EXPECT_EQ(sidecar.RestartCount(), 1u);
    EXPECT_EQ(factory->created.size(), 2u);
}

TEST_F(SidecarTest, StopsRestartingAfterLimit) {
    auto http = HealthyClient();
    auto factory = std::make_shared<ProcessFactoryState>();
    LlamaSidecarOptions options = Options();
    options.max_restarts = 1;
    LlamaSidecar sidecar(options, http, [factory](const ChildProcessOptions& process_options, spot_status& status) {
        return (*factory)(process_options, status);
    });

    ASSERT_EQ(sidecar.EnsureStarted("alpha.gguf"), SPOT_OK);
    auto now = std::chrono::steady_clock::now();

    factory->created.back()->running.store(false);
    sidecar.Tick(now);
    now += std::chrono::milliseconds{50};
    sidecar.Tick(now);
    ASSERT_EQ(sidecar.State(), SidecarState::Ready);
    EXPECT_EQ(factory->created.size(), 2u);

    factory->created.back()->running.store(false);
    now += std::chrono::milliseconds{50};
    sidecar.Tick(now);
    EXPECT_EQ(sidecar.State(), SidecarState::Failed);
    EXPECT_EQ(sidecar.RestartCount(), 1u);

    now += std::chrono::milliseconds{500};
    sidecar.Tick(now);
    EXPECT_EQ(factory->created.size(), 2u);
}

TEST_F(SidecarTest, UnloadsAfterIdleTimeout) {
    auto http = HealthyClient();
    auto factory = std::make_shared<ProcessFactoryState>();
    LlamaSidecarOptions options = Options();
    options.idle_timeout = std::chrono::milliseconds{100};
    LlamaSidecar sidecar(options, http, [factory](const ChildProcessOptions& process_options, spot_status& status) {
        return (*factory)(process_options, status);
    });

    ASSERT_EQ(sidecar.EnsureStarted("alpha.gguf"), SPOT_OK);
    const auto started = std::chrono::steady_clock::now();
    sidecar.Tick(started + std::chrono::milliseconds{50});
    EXPECT_EQ(sidecar.State(), SidecarState::Ready);

    sidecar.Tick(started + std::chrono::milliseconds{200});
    EXPECT_EQ(sidecar.State(), SidecarState::Stopped);
    EXPECT_EQ(factory->created.front()->kills.load(), 1);
}

TEST(SidecarStateNames, AreFixedAsciiMarkers) {
    EXPECT_STREQ(spot::services::SidecarStateName(SidecarState::Stopped), "stopped");
    EXPECT_STREQ(spot::services::SidecarStateName(SidecarState::Starting), "starting");
    EXPECT_STREQ(spot::services::SidecarStateName(SidecarState::Ready), "ready");
    EXPECT_STREQ(spot::services::SidecarStateName(SidecarState::Failed), "failed");
}

} // namespace
