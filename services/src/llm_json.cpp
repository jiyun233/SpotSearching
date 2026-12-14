#include "spot/services/llm_json.h"

#include <cstdlib>
#include <utility>

namespace spot::services {

LlmJsonWriter::LlmJsonWriter() noexcept : doc_(yyjson_mut_doc_new(nullptr)) {}

LlmJsonWriter::~LlmJsonWriter() {
    if (doc_ != nullptr) {
        yyjson_mut_doc_free(doc_);
    }
}

bool LlmJsonWriter::valid() const noexcept {
    return doc_ != nullptr;
}

yyjson_mut_doc* LlmJsonWriter::doc() const noexcept {
    return doc_;
}

std::string LlmJsonWriter::Write() const {
    if (doc_ == nullptr) {
        return {};
    }
    char* text = yyjson_mut_write(doc_, 0, nullptr);
    if (text == nullptr) {
        return {};
    }
    std::string out(text);
    std::free(text);
    return out;
}

LlmJsonReader::LlmJsonReader(std::string_view json) : buffer_(json) {
    yyjson_read_err error{};
    doc_ = yyjson_read_opts(buffer_.data(), buffer_.size(), 0, nullptr, &error);
}

LlmJsonReader::~LlmJsonReader() {
    if (doc_ != nullptr) {
        yyjson_doc_free(doc_);
    }
}

yyjson_val* LlmJsonReader::root() const noexcept {
    return doc_ != nullptr ? yyjson_doc_get_root(doc_) : nullptr;
}

} // namespace spot::services
