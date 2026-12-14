#pragma once

#include <string>
#include <string_view>

#include <yyjson.h>

namespace spot::services {

/*
 * AI 请求与响应共用的 yyjson 包装。两个类都不可拷贝，析构时释放自己持有的文档。
 * 只在 services 内部使用，不跨层暴露 yyjson 类型。
 */
class LlmJsonWriter {
  public:
    LlmJsonWriter() noexcept;
    ~LlmJsonWriter();

    LlmJsonWriter(const LlmJsonWriter&) = delete;
    LlmJsonWriter& operator=(const LlmJsonWriter&) = delete;

    bool valid() const noexcept;
    yyjson_mut_doc* doc() const noexcept;

    /* 失败返回空串。 */
    std::string Write() const;

  private:
    yyjson_mut_doc* doc_ = nullptr;
};

class LlmJsonReader {
  public:
    explicit LlmJsonReader(std::string_view json);
    ~LlmJsonReader();

    LlmJsonReader(const LlmJsonReader&) = delete;
    LlmJsonReader& operator=(const LlmJsonReader&) = delete;

    yyjson_val* root() const noexcept;

  private:
    std::string buffer_;
    yyjson_doc* doc_ = nullptr;
};

} // namespace spot::services
