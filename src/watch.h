#pragma once
#include "config.h"
#include "metrics.h"
#include <cstdint>
#include <vector>

namespace monitor {
struct WatchResult {
    bool ready = false, identity_changed = false;
    std::uint32_t missing_mask = 0;
    std::vector<ProcessInfo> processes;
};
class WatchSet {
public:
    explicit WatchSet(const Config&);
    WatchResult poll(std::uint64_t now);
private:
    bool inspect(int pid, const std::string& name, ProcessInfo&) const;
    bool required_threads(const std::string& process, const ProcessInfo&) const;
    void discover();
    const Config& config_;
    std::vector<ProcessInfo> cached_;
    std::vector<bool> ambiguous_;
    std::uint64_t next_discovery_ = 0;
};
enum class GateEvent { waiting, opened, running, lost, restarted };
class Gate {
public:
    explicit Gate(unsigned stable) : required_(stable) {}
    GateEvent update(bool ready, bool changed);
    bool active() const { return active_; }
private:
    unsigned required_, consecutive_ = 0;
    bool active_ = false;
};
}
