#include "alert.h"
#include "config.h"
#include "metrics.h"
#include "watch.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {
void require(bool value, const char* message)
{
    if (!value) { throw std::runtime_error(message); }
    return;
}
std::string process(int pid, const std::string& comm, char state, unsigned start)
{
    std::string text = std::to_string(pid) + " (" + comm + ") " + state;
    for (unsigned field = 4; field <= 24; ++field) {
        text += " " + std::to_string(field == 14 ? 10 : field == 15 ? 20 : field == 22 ? start : field == 24 ? 100 : 0);
    }
    return text;
}
void write(const std::string& path, const std::string& text)
{
    std::ofstream output(path); output << text;
    require(output.good(), "write fixture"); return;
}
void parsers()
{
    monitor::CpuSnapshot first, second;
    require(monitor::parse_cpu("cpu 100 0 20 200 10 5 5 0 100 0\ncpu0 100 0 20 200 10 5 5 0\n", first), "cpu first");
    require(monitor::parse_cpu("cpu 110 0 20 210 10 5 5 0 110 0\ncpu0 110 0 20 210 10 5 5 0\n", second), "cpu second");
    const auto delta = monitor::cpu_delta(first.all, second.all);
    require(delta.busy && std::abs(*delta.busy - 50) < 0.001 && delta.total == 20, "guest not duplicated");
    require(!monitor::cpu_delta(second.all, first.all).busy, "counter reset is NA");
    require(!monitor::cpu_delta(first.all, first.all).busy, "zero interval is NA");
    require(!monitor::parse_cpu("cpu 1 bad 2 3\n", first), "invalid cpu rejected");
    const auto memory = monitor::parse_memory("MemTotal: 1000 kB\nMemFree: 1 kB\nMemAvailable: 300 kB\n");
    require(memory.used_percent && *memory.used_percent == 70, "available not free");
    require(!monitor::parse_memory("MemTotal: 1000 kB\nMemFree: 1 kB\n").used_percent, "missing available is NA");
    require(!monitor::parse_memory("MemTotal: 100 kB\nMemAvailable: 300 kB\n").used_percent, "invalid memory rejected");
    monitor::ProcessInfo info;
    require(monitor::parse_process(process(123, "weird ) name", 'S', 42), info), "stat comm parentheses");
    require(info.start == 42 && info.user == 10 && info.system == 20 && info.comm == "weird ) name", "stat fields aligned");
    require(!monitor::parse_process("123 (short) S 1", info), "short stat rejected");
    const auto pool = monitor::parse_pool("heap_name pa_start length avail used HighPeak\nheap0 20000000 1000 0400 0c00 0c00\n", "heap0");
    require(pool.used_percent && *pool.used_percent == 75 && *pool.total_bytes == 4096, "MMA hex bytes");
    require(!monitor::parse_pool("heap0 0 1000 0400\n", "heap0").used_percent, "unknown MMA layout rejected");
    require(monitor::parse_bandwidth("BW1 1000 950\n", 2000) == monitor::Value{95}, "passive bandwidth");
    require(!monitor::parse_bandwidth("BW1 1000 950", 7000), "stale bandwidth");
    require(!monitor::parse_bandwidth("BW1 9000 950", 2000), "future bandwidth");
    require(!monitor::parse_bandwidth("BW1 1000 1001", 2000), "invalid bandwidth");
    monitor::Summary summary; summary.add({}); summary.add(20); summary.add(40);
    require(summary.encode() == "2:30.0:20.0:40.0", "summary excludes NA");
    return;
}
void states()
{
    monitor::Alert alert(95, 60000);
    require(alert.update(95, 0) == monitor::AlertEvent::none, "equal is not over");
    require(alert.update(96, 1000) == monitor::AlertEvent::begin, "begin");
    require(alert.update(99, 2000) == monitor::AlertEvent::none, "dedup");
    require(alert.update({}, 3000) == monitor::AlertEvent::unavailable && alert.active(), "NA is not recovery");
    require(alert.update({}, 4000) == monitor::AlertEvent::none, "NA dedup");
    require(alert.update(98, 61000) == monitor::AlertEvent::repeat && alert.peak() == 99, "hold retains peak");
    require(alert.update(94, 62000) == monitor::AlertEvent::none, "hysteresis");
    require(alert.update(92, 63000) == monitor::AlertEvent::recovered, "recovery");
    monitor::Gate gate(2);
    require(gate.update(false, false) == monitor::GateEvent::waiting, "initial wait");
    require(gate.update(true, false) == monitor::GateEvent::waiting, "stable wait");
    require(gate.update(true, false) == monitor::GateEvent::opened, "opened");
    require(gate.update(false, false) == monitor::GateEvent::lost, "lost once");
    require(gate.update(false, false) == monitor::GateEvent::waiting, "lost dedup");
    gate.update(true, false); gate.update(true, false);
    require(gate.update(true, true) == monitor::GateEvent::restarted && !gate.active(), "restart resets baseline");
    monitor::Gate warming(2);
    warming.update(true, false);
    require(warming.update(true, true) == monitor::GateEvent::waiting, "identity change resets stability count");
    require(warming.update(true, false) == monitor::GateEvent::opened, "new identity becomes stable");
    return;
}
void watch()
{
    char temp[] = "/tmp/monitor-core-XXXXXX";
    const char* root = ::mkdtemp(temp); require(root, "mkdtemp");
    const std::string path = root;
    require(::mkdir((path + "/123").c_str(), 0700) == 0, "mkdir pid");
    write(path + "/123/stat", process(123, "camera", 'S', 1));
    monitor::Config config; config.proc_root = path; config.watches = {"camera"};
    monitor::WatchSet set(config);
    require(set.poll(0).ready, "discover");
    write(path + "/123/stat", process(123, "camera", 'S', 2));
    require(set.poll(1000).identity_changed, "PID reuse");
    write(path + "/123/stat", process(123, "camera", 'Z', 2));
    require(!set.poll(2000).ready, "zombie not ready");
    write(path + "/123/stat", process(123, "camera", 'S', 2));
    require(::mkdir((path + "/124").c_str(), 0700) == 0, "mkdir second pid");
    write(path + "/124/stat", process(124, "camera", 'S', 3));
    require(!set.poll(6000).ready, "ambiguous process rejected");
    ::unlink((path + "/124/stat").c_str()); ::rmdir((path + "/124").c_str());
    config.threads.push_back({"camera", "worker"}); monitor::WatchSet threaded(config);
    require(!threaded.poll(0).ready, "missing required thread");
    ::mkdir((path + "/123/task").c_str(), 0700); ::mkdir((path + "/123/task/125").c_str(), 0700);
    write(path + "/123/task/125/stat", process(125, "worker", 'S', 4));
    require(threaded.poll(1000).ready, "required thread found");
    ::unlink((path + "/123/task/125/stat").c_str()); ::rmdir((path + "/123/task/125").c_str());
    ::rmdir((path + "/123/task").c_str()); ::unlink((path + "/123/stat").c_str()); ::rmdir((path + "/123").c_str()); ::rmdir(root);
    return;
}
void options()
{
    auto parse = [](std::initializer_list<const char*> words) {
        std::vector<char*> args;
        for (const auto* word : words) { args.push_back(const_cast<char*>(word)); }
        monitor::Config config; std::string error;
        return monitor::parse_config(static_cast<int>(args.size()), args.data(), config, error);
    };
    require(parse({"prog_monitor", "--watch", "camera", "--cpu-threshold", "99"}), "valid options");
    require(!parse({"prog_monitor", "--watch", "camera", "--cpu-threshold", "nan"}), "NaN rejected");
    require(!parse({"prog_monitor", "--watch", "camera", "--file-kib", "-1"}), "negative rejected");
    require(!parse({"prog_monitor", "--watch", "camera", "--watch", "camera"}), "duplicate rejected");
    require(!parse({"prog_monitor", "--watch", "camera", "--watch-thread", "other:worker"}), "thread parent required");
    return;
}
}
int main()
{
    try { parsers(); states(); watch(); options(); }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
    return 0;
}
