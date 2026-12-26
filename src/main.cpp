#include "config.h"
#include "runtime.h"
#include <cstdio>
#include <exception>

int main(int argc, char** argv)
{
    monitor::Config config; std::string error;
    if (!monitor::parse_config(argc, argv, config, error)) {
        if (error == "help") { std::fputs(monitor::usage(), stdout); return 0; }
        std::fprintf(stderr, "prog_monitor: %s\n%s", error.c_str(), monitor::usage()); return 1;
    }
    try { return monitor::run(config); }
    catch (const std::exception& failure) { std::fprintf(stderr, "prog_monitor: %s\n", failure.what()); }
    catch (...) { std::fputs("prog_monitor: unexpected failure\n", stderr); }
    return 1;
}
