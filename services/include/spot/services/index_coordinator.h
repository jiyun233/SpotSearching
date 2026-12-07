#ifndef SPOT_SERVICES_INDEX_COORDINATOR_H
#define SPOT_SERVICES_INDEX_COORDINATOR_H

#include <filesystem>
#include <string_view>

#include "spot/common/status.h"

/*
 * 索引协调器接口。实现推迟到 P5（SQLite + 文件监控），
 * 此处只固定上层（Management Window / Search Coordinator）依赖的形状。
 *
 * 实现约束（见 docs/architecture/boundaries.md）：
 *   - SQLite 采用 WAL + 单写线程 + 每线程读连接；
 *   - 索引任务在统一线程池中执行，支持暂停/恢复；
 *   - 启动阶段不扫描全盘，只在后台增量补齐。
 */
namespace spot::services {

class IndexCoordinator {
  public:
    virtual ~IndexCoordinator() = default;

    virtual spot_status RegisterDirectory(const std::filesystem::path& directory) = 0;
    virtual spot_status RemoveDirectory(const std::filesystem::path& directory) = 0;

    virtual spot_status Start() = 0;
    virtual void Pause() = 0;
    virtual void Resume() = 0;

    /* 清空并按当前目录重新扫描；必须可取消。 */
    virtual spot_status Rebuild() = 0;

    /* 固定 ASCII 标记："idle" / "scanning" / "paused" / "error"。 */
    virtual std::string_view State() const noexcept = 0;
};

} // namespace spot::services

#endif // SPOT_SERVICES_INDEX_COORDINATOR_H
