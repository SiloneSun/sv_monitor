#include "metrics.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <limits>
#include <sstream>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

namespace monitor {
namespace {
bool uint_token(const std::string& s, std::uint64_t& result, int base = 10)
{
    if (s.empty() || s.front() == '-' || s.front() == '+') { return false; }
    char* end = nullptr; errno = 0; result = std::strtoull(s.c_str(), &end, base);
    return !errno && end == s.c_str() + s.size();
}
}
bool read_text(const std::string& path, std::string& text, std::size_t limit)
{
    text.clear();
    if (limit == 0 || limit > 65536) { return false; }
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) { return false; }
    std::array<char, 4096> buffer{};
    bool ok = true;
    for (;;) {
        const auto count = ::read(fd, buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR) { continue; }
        if (count < 0) { ok = false; break; }
        if (count == 0) { break; }
        if (text.size() + static_cast<std::size_t>(count) > limit) { ok = false; break; }
        text.append(buffer.data(), static_cast<std::size_t>(count));
    }
    ::close(fd);
    if (!ok) { text.clear(); }
    return ok;
}
bool parse_cpu(const std::string& text, CpuSnapshot& output)
{
    output = {}; bool found = false;
    std::istringstream input(text); std::string line;
    while (std::getline(input, line)) {
        std::istringstream fields(line); std::string label;
        fields >> label;
        if (label.compare(0, 3, "cpu") != 0) { continue; }
        CpuTimes times;
        for (std::size_t i = 0; i < times.ticks.size(); ++i) {
            std::string token;
            if (!(fields >> token)) { if (i < 4) { return false; } break; }
            if (!uint_token(token, times.ticks[i])) { return false; }
        }
        if (label == "cpu") { output.all = times; found = true; }
        else {
            std::uint64_t index = 0;
            if (!uint_token(label.substr(3), index) || index >= kMaxCpus || output.cores[index]) { return false; }
            output.cores[index] = times;
        }
    }
    return found;
}
CpuDelta cpu_delta(const CpuTimes& previous, const CpuTimes& current)
{
    std::array<std::uint64_t, 8> delta{}; std::uint64_t total = 0, busy = 0;
    for (std::size_t i = 0; i < delta.size(); ++i) {
        if (current.ticks[i] < previous.ticks[i]) { return {}; }
        delta[i] = current.ticks[i] - previous.ticks[i];
        if (total > std::numeric_limits<std::uint64_t>::max() - delta[i]) { return {}; }
        total += delta[i];
        if (i != 3 && i != 4 && i != 7) { busy += delta[i]; }
    }
    if (!total) { return {}; }
    return {100.0 * busy / total, 100.0 * delta[4] / total, 100.0 * delta[7] / total, total};
}
Memory parse_memory(const std::string& text)
{
    std::istringstream input(text); std::string line; Memory result;
    while (std::getline(input, line)) {
        std::istringstream fields(line); std::string key, token, unit; std::uint64_t value = 0;
        if (!(fields >> key >> token >> unit) || unit != "kB" || !uint_token(token, value)) { continue; }
        if (key == "MemTotal:") { result.total_kib = static_cast<double>(value); }
        if (key == "MemAvailable:") { result.available_kib = static_cast<double>(value); }
    }
    if (result.total_kib && result.available_kib && *result.total_kib > 0 && *result.available_kib <= *result.total_kib) {
        result.used_percent = 100.0 * (*result.total_kib - *result.available_kib) / *result.total_kib;
    }
    return result;
}
bool parse_process(const std::string& text, ProcessInfo& result)
{
    const auto left = text.find('('), right = text.rfind(')');
    if (left == std::string::npos || right == std::string::npos || right <= left) { return false; }
    std::istringstream pid_field(text.substr(0, left));
    ProcessInfo info;
    if (!(pid_field >> info.pid) || info.pid <= 0) { return false; }
    info.comm = text.substr(left + 1, right - left - 1);
    std::istringstream fields(text.substr(right + 1)); std::string token;
    if (!(fields >> info.state)) { return false; }
    for (unsigned field = 4; field <= 24; ++field) {
        if (!(fields >> token)) { return false; }
        if (field == 14 || field == 15 || field == 22) {
            std::uint64_t value = 0;
            if (!uint_token(token, value)) { return false; }
            if (field == 14) { info.user = value; }
            if (field == 15) { info.system = value; }
            if (field == 22) { info.start = value; }
        }
        if (field == 24) {
            std::uint64_t pages = 0;
            if (!uint_token(token, pages)) { return false; }
            const auto size = ::sysconf(_SC_PAGESIZE);
            if (size <= 0) { return false; }
            info.rss_kib = static_cast<double>(pages) * size / 1024.0;
        }
    }
    result = std::move(info); return true;
}
Pool parse_pool(const std::string& text, const std::string& name)
{
    // Known SigmaStar table: heap_name pa_start length avail used HighPeak (hex bytes).
    bool schema = false; std::istringstream input(text); std::string line;
    while (std::getline(input, line)) {
        if (line.find("length") != std::string::npos && line.find("avail") != std::string::npos) { schema = true; continue; }
        if (!schema) { continue; }
        std::istringstream fields(line); std::string heap, address, capacity, available;
        if (!(fields >> heap >> address >> capacity >> available) || heap != name) { continue; }
        std::uint64_t total = 0, free = 0;
        if (!uint_token(capacity, total, 16) || !uint_token(available, free, 16) || !total || free > total) { return {}; }
        return {100.0 * (total - free) / total, static_cast<double>(free), static_cast<double>(total)};
    }
    return {};
}
Value parse_bandwidth(const std::string& text, std::uint64_t now)
{
    std::istringstream input(text); std::string magic, stamp, value, extra;
    std::uint64_t ms = 0, permille = 0;
    if (!(input >> magic >> stamp >> value) || input >> extra || magic != "BW1" ||
        !uint_token(stamp, ms) || !uint_token(value, permille) || permille > 1000 || ms > now || now - ms > 5000) { return {}; }
    return permille / 10.0;
}
Value read_bandwidth(const std::string& path, std::uint64_t now)
{
    // Check the opened descriptor too: parent symlinks must not hide active sysfs.
    if (path.empty() || path.compare(0, 5, "/sys/") == 0 || path.compare(0, 6, "/proc/") == 0) { return {}; }
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) { return {}; }
    struct stat metadata{}; struct statfs filesystem{};
    constexpr long kProcFilesystem = 0x9fa0, kSysFilesystem = 0x62656572;
    if (::fstat(fd, &metadata) || !S_ISREG(metadata.st_mode) || ::fstatfs(fd, &filesystem) ||
        filesystem.f_type == kProcFilesystem || filesystem.f_type == kSysFilesystem) { ::close(fd); return {}; }
    std::array<char, 257> buffer{}; std::size_t size = 0; bool ok = true;
    for (;;) {
        const auto count = ::read(fd, buffer.data() + size, buffer.size() - size);
        if (count < 0 && errno == EINTR) { continue; }
        if (count < 0) { ok = false; break; }
        if (!count) { break; }
        size += static_cast<std::size_t>(count);
        if (size == buffer.size()) { ok = false; break; }
    }
    ::close(fd);
    return ok ? parse_bandwidth(std::string(buffer.data(), size), now) : Value{};
}
std::uint64_t monotonic_ms()
{
    timespec time{}; ::clock_gettime(CLOCK_MONOTONIC, &time);
    return static_cast<std::uint64_t>(time.tv_sec) * 1000 + time.tv_nsec / 1000000;
}
std::string number(Value value)
{
    if (!value || !std::isfinite(*value)) { return "NA"; }
    char buffer[48]{}; std::snprintf(buffer, sizeof(buffer), "%.1f", *value); return buffer;
}
void Summary::add(Value value)
{
    if (value && std::isfinite(*value)) {
        if (!valid) { low = high = *value; }
        low = std::min(low, *value); high = std::max(high, *value); sum += *value; ++valid;
    }
    return;
}
std::string Summary::encode() const
{
    if (!valid) { return "0:NA:NA:NA"; }
    return std::to_string(valid) + ":" + number(sum / valid) + ":" + number(low) + ":" + number(high);
}
}
