#include "config.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace monitor {
namespace {
bool name_ok(const std::string& name)
{
    return !name.empty() && name.size() <= 127 && name.find_first_of("/,:;\n\r\t ") == std::string::npos;
}
bool unsigned_value(const std::string& text, std::uint64_t& value)
{
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) { return false; }
    char* end = nullptr; errno = 0;
    value = std::strtoull(text.c_str(), &end, 10);
    return errno == 0 && end && *end == '\0';
}
bool percent(const std::string& text, double& value)
{
    if (text.empty()) { return false; }
    char* end = nullptr; errno = 0; value = std::strtod(text.c_str(), &end);
    return errno == 0 && end == text.c_str() + text.size() && std::isfinite(value) && value > 0 && value <= 100;
}
}
const char* usage()
{
    return "prog_monitor --watch EXE [--watch EXE ...]\n"
           "  --watch-thread EXE:COMM   optional required thread (COMM <=15 bytes)\n"
           "  --log-dir PATH           default /userdata/log\n"
           "  --cpu-threshold PCT --core-threshold PCT --memory-threshold PCT\n"
           "  --mma-threshold PCT --bandwidth-threshold PCT (defaults 95)\n"
           "  --mma PATH:POOL          optional SigmaStar heap table, repeatable\n"
           "  --bandwidth-snapshot PATH  passive regular BW1 snapshot, NOT MIU sysfs\n"
           "  --sample-ms N (1000) --routine-seconds N (10) --repeat-seconds N (60)\n"
           "  --ready-samples N (2) --file-kib N (1024)\n"
           "  --routine-files N (2) --warning-files N (3)\n"
           "  --proc-root PATH         procfs fixture root, normally /proc\n"
           "  --help\n";
}
bool parse_config(int argc, char** argv, Config& c, std::string& error)
{
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (key == "--help") { error = "help"; return false; }
        if (++i >= argc) { error = "missing value for " + key; return false; }
        const std::string value = argv[i];
        if (key == "--watch") {
            if (!name_ok(value) || c.watches.size() >= kMaxTargets ||
                std::find(c.watches.begin(), c.watches.end(), value) != c.watches.end()) {
                error = "invalid, duplicate or excessive --watch"; return false;
            }
            c.watches.push_back(value);
        } else if (key == "--watch-thread" || key == "--mma") {
            const auto at = value.rfind(':');
            if (at == std::string::npos) { error = "expected name:name for " + key; return false; }
            const auto first = value.substr(0, at), second = value.substr(at + 1);
            if (!name_ok(second)) { error = "invalid name for " + key; return false; }
            if (key == "--watch-thread") {
                if (!name_ok(first) || second.size() > 15 || c.threads.size() >= kMaxTargets) {
                    error = "invalid or excessive thread"; return false;
                }
                c.threads.push_back({first, second});
            } else {
                if (first.empty() || first.size() > 4095 || first.front() != '/' || c.pools.size() >= kMaxPools) {
                    error = "MMA path must be absolute; maximum 8 pools"; return false;
                }
                c.pools.push_back({first, second});
            }
        } else if (key == "--log-dir" || key == "--proc-root" || key == "--bandwidth-snapshot") {
            if (value.empty() || value.size() > 4095 || value.front() != '/' || value.find_first_of("\r\n\t") != std::string::npos) {
                error = "expected absolute path for " + key; return false;
            }
            if (key == "--log-dir") { c.log_dir = value; }
            else if (key == "--proc-root") { c.proc_root = value; }
            else { c.bandwidth_snapshot = value; }
        } else if (key == "--cpu-threshold" || key == "--core-threshold" || key == "--memory-threshold" ||
                   key == "--mma-threshold" || key == "--bandwidth-threshold") {
            double parsed = 0;
            if (!percent(value, parsed)) { error = "percentage must be in (0,100]"; return false; }
            if (key == "--cpu-threshold") { c.cpu_threshold = parsed; }
            if (key == "--core-threshold") { c.core_threshold = parsed; }
            if (key == "--memory-threshold") { c.memory_threshold = parsed; }
            if (key == "--mma-threshold") { c.mma_threshold = parsed; }
            if (key == "--bandwidth-threshold") { c.bandwidth_threshold = parsed; }
        } else {
            std::uint64_t parsed = 0;
            if (!unsigned_value(value, parsed)) { error = "invalid option/value: " + key; return false; }
            if (key == "--sample-ms" && parsed >= 200 && parsed <= 60000) { c.sample_ms = parsed; }
            else if (key == "--routine-seconds" && parsed >= 1 && parsed <= 3600) { c.routine_seconds = parsed; }
            else if (key == "--repeat-seconds" && parsed >= 5 && parsed <= 86400) { c.repeat_seconds = parsed; }
            else if (key == "--ready-samples" && parsed >= 1 && parsed <= 60) { c.ready_samples = parsed; }
            else if (key == "--file-kib" && parsed >= 16 && parsed <= 65536) { c.file_bytes = parsed * 1024; }
            else if (key == "--routine-files" && parsed >= 1 && parsed <= 16) { c.routine_files = parsed; }
            else if (key == "--warning-files" && parsed >= 1 && parsed <= 16) { c.warning_files = parsed; }
            else { error = "unknown option or value out of range: " + key; return false; }
        }
    }
    if (c.watches.empty()) { error = "at least one --watch is required"; return false; }
    for (const auto& thread : c.threads) {
        if (std::find(c.watches.begin(), c.watches.end(), thread.process) == c.watches.end()) {
            error = "--watch-thread process must also appear in --watch"; return false;
        }
    }
    if (c.routine_seconds * 1000 < c.sample_ms) { error = "routine interval must be >= sample interval"; return false; }
    return true;
}
}
