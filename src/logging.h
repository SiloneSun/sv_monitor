#pragma once
#include "config.h"
#include <cstdint>
#include <memory>
#include <string>

namespace monitor {
struct LogStats { std::uint64_t routine_dropped = 0, warning_dropped = 0, io_errors = 0, rejected = 0; };
class Logs {
public:
    Logs(const Config&, std::string header);
    ~Logs();
    Logs(const Logs&) = delete;
    Logs& operator=(const Logs&) = delete;
    bool routine(const std::string&);
    bool warning(const std::string&, bool durable = true);
    LogStats statistics() const;
    void close();
private:
    struct Implementation;
    std::unique_ptr<Implementation> implementation_;
};
}
