#pragma once
#include "config.h"
#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace monitor {
using Value = std::optional<double>;
struct CpuTimes { std::array<std::uint64_t, 8> ticks{}; };
struct CpuSnapshot {
    CpuTimes all;
    std::array<std::optional<CpuTimes>, kMaxCpus> cores{};
};
struct CpuDelta { Value busy, iowait, steal; std::uint64_t total = 0; };
struct ProcessInfo {
    int pid = 0;
    std::string comm;
    char state = '?';
    std::uint64_t start = 0, user = 0, system = 0;
    Value rss_kib;
};
struct Memory { Value used_percent, available_kib, total_kib; };
struct Pool { Value used_percent, available_bytes, total_bytes; };
bool read_text(const std::string& path, std::string& text, std::size_t limit = 65536);
bool parse_cpu(const std::string&, CpuSnapshot&);
CpuDelta cpu_delta(const CpuTimes&, const CpuTimes&);
Memory parse_memory(const std::string&);
bool parse_process(const std::string&, ProcessInfo&);
Pool parse_pool(const std::string&, const std::string& name);
Value parse_bandwidth(const std::string&, std::uint64_t now_ms);
Value read_bandwidth(const std::string&, std::uint64_t now_ms);
std::uint64_t monotonic_ms();
std::string number(Value);
struct Summary {
    std::uint64_t valid = 0;
    double sum = 0, low = 0, high = 0;
    void add(Value);
    std::string encode() const;
};
}
