#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace monitor {
constexpr std::size_t kMaxTargets = 16;
constexpr std::size_t kMaxPools = 8;
constexpr std::size_t kMaxCpus = 256;
constexpr std::size_t kRecordBytes = 4096;
struct ThreadSpec { std::string process, name; };
struct PoolSpec { std::string path, name; };
struct Config {
    std::string log_dir = "/userdata/log";
    std::string proc_root = "/proc";
    std::string bandwidth_snapshot;
    std::vector<std::string> watches;
    std::vector<ThreadSpec> threads;
    std::vector<PoolSpec> pools;
    unsigned sample_ms = 1000, routine_seconds = 10, repeat_seconds = 60;
    unsigned ready_samples = 2;
    double cpu_threshold = 95, core_threshold = 95, memory_threshold = 95;
    double mma_threshold = 95, bandwidth_threshold = 95;
    std::size_t file_bytes = 1024 * 1024;
    unsigned routine_files = 2, warning_files = 3;
};
bool parse_config(int argc, char** argv, Config&, std::string& error);
const char* usage();
}
