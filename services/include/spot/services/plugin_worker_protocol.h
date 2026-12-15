#ifndef SPOT_SERVICES_PLUGIN_WORKER_PROTOCOL_H
#define SPOT_SERVICES_PLUGIN_WORKER_PROTOCOL_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

/*
 * 插件宿主与独立插件工作进程（spot_plugin_worker.exe）之间的私有 IPC 协议。
 *
 * 帧格式：
 *   FrameHeader{ uint32_t type; uint32_t size; } + size 字节负载（本机字节序）。
 * 负载由若干 u32 / i32 / string（u32 长度 + UTF-8 字节，无结尾 NUL）组成。
 * 单帧负载上限 kMaxFramePayload，字符串上限 kMaxStringBytes，越界一律视为协议错误。
 */
namespace spot::services::plugin_ipc {

inline constexpr std::uint32_t kMaxFramePayload = 16u * 1024u * 1024u;
inline constexpr std::uint32_t kMaxStringBytes = 1u * 1024u * 1024u;

enum MessageType : std::uint32_t {
    /* 宿主 -> 工作进程 */
    kCmdInit = 1,     /* u32 granted_capabilities */
    kCmdSearch = 2,   /* str query, u32 max_results */
    kCmdShutdown = 3, /* 空 */
    kCmdQuit = 4,     /* 空；工作进程直接退出 */

    /* 工作进程 -> 宿主 */
    kMsgHello = 10,          /* i32 status, str detail, 成功时附 metadata/export 信息 */
    kMsgInitResult = 11,     /* i32 status */
    kMsgSearchResult = 12,   /* i32 status, u32 count, count 条结果 */
    kMsgShutdownResult = 13, /* i32 status */
    kMsgLog = 14,            /* u32 level, str message */
    kMsgError = 15           /* str detail */
};

struct FrameHeader {
    std::uint32_t type = 0;
    std::uint32_t size = 0;
};

struct WireResultHeader {
    std::uint32_t score = 0;
    std::uint32_t kind = 0;
    std::uint32_t title_size = 0;
    std::uint32_t subtitle_size = 0;
    std::uint32_t target_size = 0;
};

class PayloadWriter {
  public:
    void U32(std::uint32_t value) {
        const std::size_t offset = bytes_.size();
        bytes_.resize(offset + sizeof(value));
        std::memcpy(bytes_.data() + offset, &value, sizeof(value));
    }

    void I32(std::int32_t value) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        U32(bits);
    }

    void Bytes(const void* data, std::size_t size) {
        const std::size_t offset = bytes_.size();
        bytes_.resize(offset + size);
        if (size != 0) {
            std::memcpy(bytes_.data() + offset, data, size);
        }
    }

    void Str(std::string_view text) {
        const std::size_t length = text.size() > kMaxStringBytes ? kMaxStringBytes : text.size();
        U32(static_cast<std::uint32_t>(length));
        Bytes(text.data(), length);
    }

    const std::vector<std::uint8_t>& Data() const noexcept {
        return bytes_;
    }

    std::vector<std::uint8_t> Take() noexcept {
        return std::move(bytes_);
    }

  private:
    std::vector<std::uint8_t> bytes_;
};

class PayloadReader {
  public:
    PayloadReader(const std::uint8_t* data, std::size_t size) noexcept : data_(data), size_(size) {}

    bool U32(std::uint32_t& out) {
        if (!Bytes(&out, sizeof(out))) {
            return false;
        }
        return true;
    }

    bool I32(std::int32_t& out) {
        std::uint32_t bits = 0;
        if (!U32(bits)) {
            return false;
        }
        std::memcpy(&out, &bits, sizeof(out));
        return true;
    }

    bool Bytes(void* out, std::size_t count) {
        if (count > size_ - offset_) {
            return false;
        }
        if (count != 0) {
            std::memcpy(out, data_ + offset_, count);
        }
        offset_ += count;
        return true;
    }

    bool Str(std::string& out) {
        std::uint32_t length = 0;
        if (!U32(length) || length > kMaxStringBytes || length > size_ - offset_) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(data_ + offset_), length);
        offset_ += length;
        return true;
    }

    bool AtEnd() const noexcept {
        return offset_ == size_;
    }

  private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t offset_ = 0;
};

} // namespace spot::services::plugin_ipc

#endif // SPOT_SERVICES_PLUGIN_WORKER_PROTOCOL_H
