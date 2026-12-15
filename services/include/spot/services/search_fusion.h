#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "spot/services/search_coordinator.h"

/*
 * Search Fusion：把本地（L0/L1/L2）结果与深度/网络（L3）结果合并为一份列表。
 * 规则：
 *   1. 按规范化 key 去重，同一实体只保留原始分数更高的一条（同分保留来源层级更高者）；
 *   2. 跨层/多来源共识重评分：同一实体来自 N 个不同来源时加
 *      min((N - 1) * kFusionAgreementBonus, kFusionAgreementBonusMax) 分；
 *   3. 按重评分后的 score 降序、同分 id 升序排序并截断到 limit。
 * 每个条目的 source 字段原样保留，UI 据此展示来源标签。函数幂等：对已融合结果再次调用
 * 不会重复加共识分（去重后每个 key 只剩一个来源）。
 */
namespace spot::services {

/* 每多一个不同来源的共识加成与上限。 */
inline constexpr std::uint32_t kFusionAgreementBonus = 25;
inline constexpr std::uint32_t kFusionAgreementBonusMax = 75;

/* 文件/文件夹/应用按规范化路径生成 key；web 按小写且去尾斜杠的 URL；否则按标题。 */
std::string SearchFusionKey(const SearchItem& item);

void FuseSearchResults(std::vector<SearchItem>& items, std::size_t limit);

} // namespace spot::services
