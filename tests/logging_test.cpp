#include "logging.h"
#include "metrics.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
void require(bool value, const char* message)
{
    if (!value) { throw std::runtime_error(message); }
    return;
}
bool exists(const std::string& path) { struct stat info{}; return ::stat(path.c_str(), &info) == 0; }
std::string read(const std::string& path)
{
    std::string result; require(monitor::read_text(path, result), "read log"); return result;
}
void test_logging()
{
    char temporary[] = "/tmp/monitor-logging-XXXXXX";
    const char* directory = ::mkdtemp(temporary); require(directory, "mkdtemp");
    monitor::Config config; config.log_dir = directory; config.file_bytes = 16384;
    const auto routine = config.log_dir + "/monitor_routine.log";
    const auto warning = config.log_dir + "/monitor_warning.log";
    const std::string header = "#MONITOR,1,session=test\n#columns=test\n";
    {
        monitor::Logs logs(config, header);
        bool refused = false;
        try { monitor::Logs duplicate(config, header); } catch (...) { refused = true; }
        require(refused, "single instance lock");
        require(!logs.routine("bad\nrecord"), "multiline rejected");
        require(logs.warning("warning-before-routine-load"), "warning accepted");
        for (int i = 0; i < 400; ++i) {
            logs.routine("r" + std::to_string(i) + ',' + std::string(255, 'x'));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        logs.close();
        require(logs.statistics().io_errors == 0, "logger healthy");
        require(read(warning).find("warning-before-routine-load") != std::string::npos, "routine did not overwrite warning");
        require(exists(config.log_dir + "/monitor_routine.1.log"), "routine rotated");
        require(!exists(config.log_dir + "/monitor_routine.2.log"), "two routine files total");
        for (const auto& path : {routine, config.log_dir + "/monitor_routine.1.log", warning}) {
            const auto text = read(path);
            require(text.compare(0, header.size(), header) == 0 && text.size() <= config.file_bytes, "headers and bound");
        }
    }
    const auto saved = read(warning);
    {
        monitor::Logs logs(config, header); logs.close();
    }
    require(read(warning).compare(0, saved.size(), saved) == 0, "restart preserved warnings");
    {
        monitor::Logs logs(config, header);
        for (int i = 0; i < 400; ++i) {
            logs.warning("w" + std::to_string(i) + ',' + std::string(255, 'y'), false);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        logs.close();
        require(exists(config.log_dir + "/monitor_warning.2.log"), "three warning files");
        require(!exists(config.log_dir + "/monitor_warning.3.log"), "no fourth warning");
    }
    {
        monitor::Logs logs(config, header);
        const auto blocked = config.log_dir + "/monitor_routine.1.log";
        ::unlink(blocked.c_str()); require(::mkdir(blocked.c_str(), 0700) == 0, "inject routine rotation failure");
        for (int i = 0; i < 150; ++i) {
            logs.routine(std::string(300, 'z'));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        logs.warning("warning-after-routine-io-failure"); logs.close();
        require(logs.statistics().io_errors == 1, "failed sink disabled once");
        require(read(warning).find("warning-after-routine-io-failure") != std::string::npos, "warning survives routine sink failure");
        ::rmdir(blocked.c_str());
    }
    for (const char* name : {"monitor_routine.log", "monitor_routine.1.log", "monitor_warning.log", "monitor_warning.1.log", "monitor_warning.2.log", "monitor.lock"}) {
        ::unlink((config.log_dir + "/" + name).c_str());
    }
    ::rmdir(directory); return;
}
}
int main()
{
    try { test_logging(); }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
    return 0;
}
