#pragma once
#include "metrics.h"
#include <algorithm>
#include <cstdint>

namespace monitor {
enum class AlertEvent { none, begin, repeat, recovered, unavailable };
class Alert {
public:
    explicit Alert(double threshold = 95, std::uint64_t repeat_ms = 60000)
        : threshold_(threshold), repeat_ms_(repeat_ms) {}
    AlertEvent update(Value value, std::uint64_t now)
    {
        if (!value) {
            if (!missing_) { missing_ = true; return AlertEvent::unavailable; }
            return AlertEvent::none;
        }
        missing_ = false;
        if (!active_) {
            if (*value > threshold_) {
                active_ = true; has_begin_ = true; first_ = last_ = now; peak_ = *value; return AlertEvent::begin;
            }
            return AlertEvent::none;
        }
        peak_ = std::max(peak_, *value);
        if (*value < std::max(0.0, threshold_ - 2.0) || (threshold_ <= 2 && *value == 0)) {
            active_ = false; return AlertEvent::recovered;
        }
        if (now >= last_ && now - last_ >= repeat_ms_) { last_ = now; return AlertEvent::repeat; }
        return AlertEvent::none;
    }
    std::uint64_t duration(std::uint64_t now) const { return has_begin_ && now >= first_ ? now - first_ : 0; }
    double peak() const { return peak_; }
    double threshold() const { return threshold_; }
    bool active() const { return active_; }
private:
    double threshold_, peak_ = 0;
    std::uint64_t repeat_ms_, first_ = 0, last_ = 0;
    bool active_ = false, missing_ = false, has_begin_ = false;
};
}
