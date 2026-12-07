#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "spot/core/interop.hpp"

int main(int argc, char** argv) {
    const std::size_t count = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1000000;
    if (count == 0 || count > 10000000) {
        return 2;
    }
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    spot::interop::FileIndex index;
    const spot_file_entry root{1, SPOT_FILE_NO_PARENT, SPOT_ITEM_FOLDER, spot_str_from_cstr("C:\\Benchmark"), {}};
    if (index.add(root) != SPOT_OK) {
        return 1;
    }
    constexpr std::array<const char*, 12> prefixes{"annual_report", "project_source", "meeting_notes", "archive",
                                                   "photos",        "download",       "设计报告",      "会议记录",
                                                   "预算明细",      "readme",         "configuration", "test_result"};
    for (std::size_t i = 0; i < count; ++i) {
        const std::string name = std::string(prefixes[i % prefixes.size()]) + "_" + std::to_string(i) +
                                 (i % 3 == 0   ? ".txt"
                                  : i % 3 == 1 ? ".cpp"
                                               : ".pdf");
        const spot_file_entry entry{i + 2, 0, SPOT_ITEM_FILE, spot::interop::View(name), {}};
        if (index.add(entry) != SPOT_OK) {
            return 1;
        }
    }
    if (index.build() != SPOT_OK) {
        return 1;
    }
    const double build_ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    std::printf("files=%zu build_ms=%.3f owned_memory_mib=%.3f\n", count, build_ms,
                static_cast<double>(index.memory_bytes()) / (1024.0 * 1024.0));
    std::array<spot_file_match, 20> matches{};
    std::size_t found = 0;
    std::uint64_t checksum = 0;
    for (const auto query : {"a", "r", "re", "report", "rprt", "source project", "报告", "会议", "zzzzz"}) {
        std::vector<double> times;
        for (int iteration = 0; iteration < 35; ++iteration) {
            const auto begin = Clock::now();
            if (index.search(query, matches, found) != SPOT_OK) {
                return 1;
            }
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
            if (iteration >= 5) {
                times.push_back(ms);
            }
            if (found > 0) {
                checksum += matches[0].ordinal;
            }
        }
        std::sort(times.begin(), times.end());
        std::printf("query=%s count=%zu p50_ms=%.3f p95_ms=%.3f\n", query, found, times[15], times[28]);
    }
    std::printf("checksum=%llu\n", static_cast<unsigned long long>(checksum));
}
