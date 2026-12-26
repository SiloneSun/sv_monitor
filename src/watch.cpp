#include "watch.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <dirent.h>
#include <unistd.h>

namespace monitor {
namespace {
bool numeric_pid(const char* name, int& pid)
{
    if (!name || !*name) { return false; }
    for (const char* p = name; *p; ++p) { if (*p < '0' || *p > '9') { return false; } }
    errno = 0; char* end = nullptr;
    const auto value = std::strtol(name, &end, 10);
    if (errno || !end || *end || value <= 0 || value > INT_MAX) { return false; }
    pid = static_cast<int>(value); return true;
}
bool alive(char state) { return state != 'Z' && state != 'X' && state != 'x'; }
std::string executable_name(const std::string& root)
{
    std::array<char, 4096> executable{};
    const auto count = ::readlink((root + "/exe").c_str(), executable.data(), executable.size() - 1);
    if (count <= 0 || static_cast<std::size_t>(count) >= executable.size() - 1) { return {}; }
    std::string path(executable.data(), static_cast<std::size_t>(count));
    const std::string suffix = " (deleted)";
    if (path.size() >= suffix.size() && path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0) {
        path.resize(path.size() - suffix.size());
    }
    const auto slash = path.find_last_of('/');
    return path.substr(slash == std::string::npos ? 0 : slash + 1);
}
}
WatchSet::WatchSet(const Config& config) : config_(config), cached_(config.watches.size()), ambiguous_(config.watches.size()) {}
bool WatchSet::inspect(int pid, const std::string& name, ProcessInfo& output) const
{
    const auto root = config_.proc_root + "/" + std::to_string(pid);
    std::string text; ProcessInfo info;
    if (!read_text(root + "/stat", text, 4096) || !parse_process(text, info) || info.pid != pid || !alive(info.state)) { return false; }
    const auto executable = executable_name(root);
    // No executable access: only untruncated comm can be matched safely.
    const bool matches = !executable.empty() ? executable == name : name.size() <= 15 && info.comm == name;
    if (!matches) { return false; }
    output = std::move(info); return true;
}
void WatchSet::discover()
{
    std::vector<ProcessInfo> found(config_.watches.size());
    std::fill(ambiguous_.begin(), ambiguous_.end(), false);
    DIR* directory = ::opendir(config_.proc_root.c_str());
    if (!directory) { std::fill(cached_.begin(), cached_.end(), ProcessInfo{}); return; }
    unsigned scanned = 0;
    while (auto* entry = ::readdir(directory)) {
        int pid = 0;
        if (!numeric_pid(entry->d_name, pid)) { continue; }
        if (++scanned > 32768) {
            std::fill(found.begin(), found.end(), ProcessInfo{});
            std::fill(ambiguous_.begin(), ambiguous_.end(), true); break;
        }
        const auto root = config_.proc_root + "/" + std::to_string(pid);
        auto name = executable_name(root);
        std::string text; ProcessInfo value;
        // Read each process stat once per discovery, not once per watched name.
        if (!read_text(root + "/stat", text, 4096) || !parse_process(text, value) || value.pid != pid || !alive(value.state)) { continue; }
        const bool fallback = name.empty();
        if (fallback) { name = value.comm; }
        for (std::size_t i = 0; i < found.size(); ++i) {
            if (config_.watches[i] != name || (fallback && name.size() > 15)) { continue; }
            if (found[i].pid) { ambiguous_[i] = true; }
            else { found[i] = value; }
        }
    }
    ::closedir(directory); cached_ = std::move(found); return;
}
bool WatchSet::required_threads(const std::string& process, const ProcessInfo& parent) const
{
    for (const auto& specification : config_.threads) {
        if (specification.process != process) { continue; }
        const auto root = config_.proc_root + "/" + std::to_string(parent.pid) + "/task";
        DIR* directory = ::opendir(root.c_str());
        if (!directory) { return false; }
        bool found = false; unsigned visited = 0;
        while (auto* entry = ::readdir(directory)) {
            int tid = 0;
            if (!numeric_pid(entry->d_name, tid)) { continue; }
            if (++visited > 4096) { break; }
            std::string text; ProcessInfo thread;
            if (read_text(root + "/" + entry->d_name + "/stat", text, 4096) && parse_process(text, thread) &&
                thread.comm == specification.name && alive(thread.state)) { found = true; break; }
        }
        ::closedir(directory);
        if (!found) { return false; }
    }
    return true;
}
WatchResult WatchSet::poll(std::uint64_t now)
{
    const auto before = cached_;
    if (now >= next_discovery_) { discover(); next_discovery_ = now + 5000; }
    WatchResult result; result.ready = true; result.processes.resize(cached_.size());
    for (std::size_t i = 0; i < cached_.size(); ++i) {
        ProcessInfo current;
        if (ambiguous_[i] || !cached_[i].pid || !inspect(cached_[i].pid, config_.watches[i], current) ||
            !required_threads(config_.watches[i], current)) {
            result.ready = false; result.missing_mask |= std::uint32_t{1} << i;
            continue;
        }
        if (before[i].pid && (before[i].pid != current.pid || before[i].start != current.start)) { result.identity_changed = true; }
        cached_[i] = current; result.processes[i] = std::move(current);
    }
    return result;
}
GateEvent Gate::update(bool ready, bool changed)
{
    if (active_ && (!ready || changed)) {
        active_ = false; consecutive_ = 0;
        return changed && ready ? GateEvent::restarted : GateEvent::lost;
    }
    if (!ready) { consecutive_ = 0; return GateEvent::waiting; }
    if (active_) { return GateEvent::running; }
    if (changed) { consecutive_ = 0; }
    if (++consecutive_ >= required_) { active_ = true; return GateEvent::opened; }
    return GateEvent::waiting;
}
}
