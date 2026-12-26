#include "runtime.h"
#include "alert.h"
#include "logging.h"
#include "metrics.h"
#include "watch.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <ctime>
#include <sstream>
#include <stdexcept>
#include <string>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace monitor {
namespace {
volatile std::sig_atomic_t stop_requested = 0;
void signal_handler(int) { stop_requested = 1; return; }
constexpr std::size_t kSystemMetrics = 9;
using SystemValues = std::array<Value, kSystemMetrics>;
using SystemSummary = std::array<Summary, kSystemMetrics>;
std::string safe_boot_id(const Config& config)
{
    std::string value;
    if (!read_text(config.proc_root + "/sys/kernel/random/boot_id", value, 128)) { return "unknown"; }
    value.erase(std::remove(value.begin(), value.end(), '\n'), value.end());
    if (value.empty() || value.find_first_not_of("0123456789abcdefABCDEF-") != std::string::npos) { return "unknown"; }
    return value;
}
std::string header(const Config& config, const std::string& session)
{
    std::ostringstream output;
    output << "#MONITOR,1,session=" << session << ",boot=" << safe_boot_id(config)
           << ",epoch_s=" << std::time(nullptr) << ",mono_ms=" << monotonic_ms() << '\n'
           << "#units=pct:0..100;rss:KiB;mma:bytes;time:CLOCK_MONOTONIC_ms;NA:unavailable\n"
           << "#stat=valid_count:mean:min:max;means=arithmetic_per_sample\n"
           << "#S,session,seq,mono_ms,window_ms,samples,cpu,core_max,mem_used,bw,mem_available_kib,iowait,steal,self_cpu,self_rss_kib\n"
           << "#P,session,seq,mono_ms,target_id,pid,start_ticks,cpu,rss_kib,S_seq\n"
           << "#M,session,seq,mono_ms,pool_id,used_pct,available_bytes,total_bytes,S_seq\n"
           << "#E,session,seq,mono_ms,event,detail...\n"
           << "#cpu=busy(user+nice+system+irq+softirq)/total(+idle+iowait+steal);guest_not_added\n"
           << "#process_cpu=delta(utime+stime)/delta(all_cpu_ticks);mem=(total-available)/total\n"
           << "#thresholds=" << config.cpu_threshold << ':' << config.core_threshold << ':' << config.memory_threshold
           << ':' << config.mma_threshold << ':' << config.bandwidth_threshold
           << ";order=cpu:core:memory:mma:bandwidth;hysteresis_pct=2\n"
           << "#intervals_ms=" << config.sample_ms << ':' << config.routine_seconds * 1000
           << ':' << config.repeat_seconds * 1000 << ";order=sample:routine:repeat\n"
           << "#limits=file_bytes:" << config.file_bytes << ";routine_files:" << config.routine_files
           << ";warning_files:" << config.warning_files << ";ready_samples:" << config.ready_samples << '\n';
    for (std::size_t i = 0; i < config.watches.size(); ++i) { output << "#target," << i << ',' << config.watches[i] << '\n'; }
    for (const auto& thread : config.threads) { output << "#thread," << thread.process << ',' << thread.name << '\n'; }
    for (std::size_t i = 0; i < config.pools.size(); ++i) { output << "#pool," << i << ',' << config.pools[i].name << '\n'; }
    if (!config.bandwidth_snapshot.empty()) { output << "#bandwidth=BW1_passive_snapshot;max_age_ms=5000\n"; }
    else { output << "#bandwidth=disabled\n"; }
    return output.str();
}
std::string session_id(const Config& config)
{
    std::ostringstream output;
    output << safe_boot_id(config).substr(0, 8) << '-' << std::hex << ::getpid() << '-' << monotonic_ms();
    return output.str();
}
Value process_cpu(const ProcessInfo& previous, const ProcessInfo& current, std::uint64_t total)
{
    if (!total || !previous.pid || previous.pid != current.pid || previous.start != current.start ||
        previous.user > current.user || previous.system > current.system) { return {}; }
    const double elapsed = static_cast<double>(current.user - previous.user) + (current.system - previous.system);
    if (elapsed > total) { return {}; } // Asynchronous proc reads can straddle a tick: do not invent >100%.
    return 100.0 * elapsed / total;
}
struct Window {
    std::uint64_t start = 0, samples = 0;
    SystemSummary system{};
    std::array<std::array<Summary, 2>, kMaxTargets> processes{};
    std::array<std::array<Summary, 3>, kMaxPools> pools{};
};
class Runner {
public:
    explicit Runner(const Config& config)
        : config_(config), session_(session_id(config)),
          logs_(config, header(config, session_)), watches_(config), gate_(config.ready_samples)
    {
        reset_alerts(); return;
    }
    int execute()
    {
        event(false, "START");
        std::uint64_t next = monotonic_ms();
        while (!stop_requested) {
            const auto now = monotonic_ms();
            step(now);
            next += config_.sample_ms;
            const auto finished = monotonic_ms();
            if (finished >= next) { next = finished + config_.sample_ms; }
            timespec deadline{static_cast<time_t>(next / 1000), static_cast<long>((next % 1000) * 1000000)};
            while (!stop_requested && ::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, nullptr) == EINTR) {}
        }
        emit_window(monotonic_ms()); event(false, "STOP"); logs_.close();
        const auto final = logs_.statistics();
        return final.io_errors || final.rejected || final.warning_dropped || final.routine_dropped ? 2 : 0;
    }
private:
    std::string prefix(const char* kind, std::uint64_t now)
    {
        return std::string(kind) + ',' + session_ + ',' + std::to_string(++sequence_) + ',' + std::to_string(now);
    }
    void event(bool warning, const std::string& detail)
    {
        const auto line = prefix("E", monotonic_ms()) + ',' + detail;
        if (warning) { logs_.warning(line); } else { logs_.routine(line); }
        return;
    }
    void reset_alerts()
    {
        alerts_.clear(); const auto repeat = std::uint64_t{config_.repeat_seconds} * 1000;
        for (const auto threshold : {config_.cpu_threshold, config_.core_threshold, config_.memory_threshold, config_.bandwidth_threshold}) {
            alerts_.emplace_back(threshold, repeat);
        }
        for (std::size_t i = 0; i < config_.pools.size(); ++i) { alerts_.emplace_back(config_.mma_threshold, repeat); }
        return;
    }
    void clear_baseline()
    {
        previous_cpu_.reset(); previous_processes_.clear(); previous_self_ = {};
        window_ = {}; reset_alerts(); return;
    }
    void check_alert(std::size_t index, Value value, const std::string& metric, std::uint64_t now)
    {
        auto& alert = alerts_[index]; const auto change = alert.update(value, now);
        if (change == AlertEvent::none) { return; }
        const char* type = change == AlertEvent::begin ? "HIGH" : change == AlertEvent::repeat ? "HOLD" :
                           change == AlertEvent::recovered ? "RECOVER" : "NA";
        const auto line = prefix("E", now) + ',' + type + ',' + metric + ',' + number(value) + ',' + number(alert.threshold()) + ',' +
                          std::to_string(alert.duration(now)) + ',' + number(alert.peak());
        // Unknown data is diagnostic, not a threshold violation. Preserve it in routine only.
        if (change == AlertEvent::unavailable) { logs_.routine(line); } else { logs_.warning(line); }
        if (change == AlertEvent::begin || change == AlertEvent::repeat) { warning_context(now); }
        return;
    }
    void warning_context(std::uint64_t now)
    {
        if (last_context_ == now) { return; }
        last_context_ = now;
        auto line = prefix("E", now) + ",CONTEXT";
        for (const auto& value : recent_) { line += ',' + number(value); }
        logs_.warning(line);
        for (std::size_t i = 0; i < previous_processes_.size(); ++i) {
            const auto& p = previous_processes_[i];
            logs_.warning(prefix("E", now) + ",TARGET_CONTEXT," + std::to_string(i) + ',' +
                          std::to_string(p.pid) + ',' + std::to_string(p.start) + ',' + number(p.rss_kib));
        }
        return;
    }
    void step(std::uint64_t now)
    {
        const auto begin = monotonic_ms();
        auto targets = watches_.poll(now);
        const auto transition = gate_.update(targets.ready, targets.identity_changed);
        if (transition == GateEvent::lost || transition == GateEvent::restarted) {
            emit_window(now);
            std::string detail = transition == GateEvent::lost ? "TARGET_LOST," : "TARGET_RESTART,";
            detail += std::to_string(targets.missing_mask);
            event(true, detail); warning_context(now); was_lost_ = true; clear_baseline(); return;
        }
        if (!gate_.active()) {
            if (!waiting_reported_) { event(false, "WAIT," + std::to_string(targets.missing_mask)); waiting_reported_ = true; }
            return;
        }
        if (transition == GateEvent::opened) {
            clear_baseline(); waiting_reported_ = false;
            next_output_ = now + std::uint64_t{config_.routine_seconds} * 1000;
            event(was_lost_, was_lost_ ? "TARGET_RESTORED" : "READY"); was_lost_ = false;
            for (std::size_t i = 0; i < targets.processes.size(); ++i) {
                const auto& p = targets.processes[i];
                event(false, "TARGET," + std::to_string(i) + ',' + std::to_string(p.pid) + ',' + std::to_string(p.start));
            }
        }
        std::string text; CpuSnapshot cpu; SystemValues values{}; CpuDelta delta;
        const bool cpu_ok = read_text(config_.proc_root + "/stat", text) && parse_cpu(text, cpu);
        if (cpu_ok && previous_cpu_) {
            delta = cpu_delta(previous_cpu_->all, cpu.all); values[0] = delta.busy;
            values[5] = delta.iowait; values[6] = delta.steal;
            for (std::size_t i = 0; i < kMaxCpus; ++i) {
                if (!cpu.cores[i] || !previous_cpu_->cores[i]) { continue; }
                const auto core = cpu_delta(*previous_cpu_->cores[i], *cpu.cores[i]);
                if (core.busy && (!values[1] || *core.busy > *values[1])) { values[1] = core.busy; }
            }
        }
        const auto memory = read_text(config_.proc_root + "/meminfo", text) ? parse_memory(text) : Memory{};
        values[2] = memory.used_percent; values[4] = memory.available_kib;
        if (!config_.bandwidth_snapshot.empty()) { values[3] = read_bandwidth(config_.bandwidth_snapshot, now); }
        ProcessInfo self;
        if (read_text(config_.proc_root + "/self/stat", text, 4096) && parse_process(text, self)) {
            values[7] = process_cpu(previous_self_, self, delta.total); values[8] = self.rss_kib;
        }
        previous_self_ = self;
        recent_ = values;
        if (!window_.start) { window_.start = now; }
        ++window_.samples;
        for (std::size_t i = 0; i < values.size(); ++i) { window_.system[i].add(values[i]); }
        for (std::size_t i = 0; i < targets.processes.size(); ++i) {
            const auto& current = targets.processes[i];
            const auto usage = previous_processes_.size() == targets.processes.size() ?
                               process_cpu(previous_processes_[i], current, delta.total) : Value{};
            window_.processes[i][0].add(usage); window_.processes[i][1].add(current.rss_kib);
        }
        for (std::size_t i = 0; i < config_.pools.size(); ++i) {
            const auto& spec = config_.pools[i];
            const auto pool = read_text(spec.path, text) ? parse_pool(text, spec.name) : Pool{};
            window_.pools[i][0].add(pool.used_percent); window_.pools[i][1].add(pool.available_bytes); window_.pools[i][2].add(pool.total_bytes);
            check_alert(4 + i, pool.used_percent, "mma" + std::to_string(i), now);
        }
        check_alert(0, values[0], "cpu", now); check_alert(1, values[1], "core", now);
        check_alert(2, values[2], "mem", now);
        if (!config_.bandwidth_snapshot.empty()) { check_alert(3, values[3], "bw", now); }
        previous_cpu_ = cpu_ok ? std::optional<CpuSnapshot>(cpu) : std::nullopt;
        previous_processes_ = std::move(targets.processes);
        if (monotonic_ms() - begin > config_.sample_ms / 2 && now >= next_slow_report_) {
            event(false, "SLOW," + std::to_string(monotonic_ms() - begin)); next_slow_report_ = now + 60000;
        }
        if (now >= next_output_) {
            emit_window(now); next_output_ = now + std::uint64_t{config_.routine_seconds} * 1000;
        }
        const auto stats = logs_.statistics();
        if (stats.io_errors != previous_io_errors_) {
            event(true, "LOG_IO," + std::to_string(stats.io_errors)); previous_io_errors_ = stats.io_errors;
        }
        return;
    }
    void emit_window(std::uint64_t now)
    {
        if (!window_.samples) { return; }
        std::string line = prefix("S", now) + ',' + std::to_string(now - window_.start) + ',' + std::to_string(window_.samples);
        for (const auto& statistic : window_.system) { line += ',' + statistic.encode(); }
        // Group identity is the S record sequence; following P/M records carry it explicitly.
        const auto anchor = sequence_;
        logs_.routine(line);
        for (std::size_t i = 0; i < config_.watches.size(); ++i) {
            const auto& p = previous_processes_.size() > i ? previous_processes_[i] : ProcessInfo{};
            logs_.routine(prefix("P", now) + ',' + std::to_string(i) + ',' + std::to_string(p.pid) + ',' + std::to_string(p.start) + ',' +
                          window_.processes[i][0].encode() + ',' + window_.processes[i][1].encode() + ',' + std::to_string(anchor));
        }
        for (std::size_t i = 0; i < config_.pools.size(); ++i) {
            logs_.routine(prefix("M", now) + ',' + std::to_string(i) + ',' + window_.pools[i][0].encode() + ',' +
                          window_.pools[i][1].encode() + ',' + window_.pools[i][2].encode() + ',' + std::to_string(anchor));
        }
        const auto stats = logs_.statistics();
        logs_.routine(prefix("E", now) + ",LOG," + std::to_string(stats.routine_dropped) + ',' + std::to_string(stats.warning_dropped) + ',' +
                      std::to_string(stats.io_errors) + ',' + std::to_string(stats.rejected));
        window_ = {}; window_.start = now; return;
    }
    const Config& config_;
    std::string session_;
    Logs logs_;
    WatchSet watches_;
    Gate gate_;
    std::vector<Alert> alerts_;
    std::optional<CpuSnapshot> previous_cpu_;
    std::vector<ProcessInfo> previous_processes_;
    ProcessInfo previous_self_;
    Window window_;
    SystemValues recent_{};
    std::uint64_t sequence_ = 0, next_output_ = 0, next_slow_report_ = 0, previous_io_errors_ = 0, last_context_ = 0;
    bool waiting_reported_ = false, was_lost_ = false;
};
}
int run(const Config& config)
{
    stop_requested = 0;
    struct sigaction action{}; action.sa_handler = signal_handler; ::sigemptyset(&action.sa_mask);
    if (::sigaction(SIGTERM, &action, nullptr) || ::sigaction(SIGINT, &action, nullptr)) { throw std::runtime_error("signal setup failed"); }
    Runner runner(config); return runner.execute();
}
}
