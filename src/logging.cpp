#include "logging.h"
#include <spdlog/details/file_helper.h>
#include <spdlog/details/log_msg.h>
#include <spdlog/details/null_mutex.h>
#include <spdlog/sinks/base_sink.h>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <pthread.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace monitor {
namespace {
constexpr std::size_t kRoutineQueue = 64, kWarningQueue = 32;
constexpr std::size_t kWorkerStack = 256 * 1024;
constexpr auto kFlushInterval = std::chrono::seconds(5);
using Clock = std::chrono::steady_clock;

void check_regular(const std::string& path, std::size_t maximum)
{
    struct stat metadata{};
    if (::lstat(path.c_str(), &metadata)) {
        if (errno == ENOENT) { return; }
        throw std::runtime_error("cannot inspect " + path);
    }
    if (!S_ISREG(metadata.st_mode) || metadata.st_size < 0 || static_cast<std::uint64_t>(metadata.st_size) > maximum) {
        throw std::runtime_error("existing log is not regular or exceeds configured limit: " + path);
    }
    return;
}
class RotatingSink final : public spdlog::sinks::base_sink<spdlog::details::null_mutex> {
public:
    RotatingSink(std::string base, std::size_t maximum, unsigned files, std::string header, int directory_fd)
        : base_(std::move(base)), maximum_(maximum), files_(files), header_(std::move(header)), directory_fd_(directory_fd)
    {
        if (header_.size() + kRecordBytes > maximum_) { throw std::runtime_error("log header exceeds file budget"); }
        for (unsigned i = 0; i < files_; ++i) { check_regular(filename(i), maximum_); }
        file_.open(base_); size_ = file_.size();
        if (size_ + header_.size() + (size_ ? 1 : 0) > maximum_) { rotate(); }
        else { write_header(); }
    }
    void emit(const std::string& text)
    {
        const spdlog::details::log_msg message("monitor", spdlog::level::info, spdlog::string_view_t(text.data(), text.size()));
        log(message); return;
    }
    void synchronize()
    {
        file_.flush(); file_.sync();
        if (directory_dirty_) {
            if (::fsync(directory_fd_) != 0) { throw std::runtime_error("log directory fsync failed"); }
            directory_dirty_ = false;
        }
        return;
    }
protected:
    void sink_it_(const spdlog::details::log_msg& message) override
    {
        const auto bytes = message.payload.size() + 1;
        if (bytes > kRecordBytes || bytes + header_.size() > maximum_) { throw std::runtime_error("oversized record"); }
        if (size_ + bytes > maximum_) { rotate(); }
        spdlog::memory_buf_t buffer;
        buffer.append(message.payload.begin(), message.payload.end()); buffer.push_back('\n');
        file_.write(buffer); size_ += bytes; return;
    }
    void flush_() override { file_.flush(); return; }
private:
    std::string filename(unsigned index) const
    {
        if (!index) { return base_; }
        const auto dot = base_.rfind('.');
        return base_.substr(0, dot) + "." + std::to_string(index) + base_.substr(dot);
    }
    void write_header()
    {
        spdlog::memory_buf_t buffer;
        // A previous crash may have left a partial final line. Separate the new header.
        if (size_) { buffer.push_back('\n'); }
        buffer.append(header_.data(), header_.data() + header_.size());
        file_.write(buffer); size_ += buffer.size(); directory_dirty_ = true; return;
    }
    void rotate()
    {
        file_.flush(); file_.close();
        for (unsigned i = files_ - 1; i > 0; --i) {
            const auto source = filename(i - 1), destination = filename(i);
            check_regular(source, maximum_); check_regular(destination, maximum_);
            if (::rename(source.c_str(), destination.c_str()) != 0 && errno != ENOENT) {
                throw std::runtime_error("cannot rotate " + source);
            }
        }
        file_.open(base_, true); size_ = 0; write_header(); return;
    }
    std::string base_;
    std::size_t maximum_, size_ = 0;
    unsigned files_;
    std::string header_;
    int directory_fd_;
    bool directory_dirty_ = true;
    spdlog::details::file_helper file_;
};

struct Record { std::array<char, kRecordBytes> text{}; std::size_t size = 0; bool durable = false; };
template<std::size_t Capacity> struct Queue {
    std::array<Record, Capacity> items{};
    std::size_t first = 0, count = 0;
    std::uint64_t dropped = 0;
    void push(const std::string& text, bool durable)
    {
        if (count == Capacity) { first = (first + 1) % Capacity; --count; ++dropped; }
        auto& item = items[(first + count) % Capacity];
        std::memcpy(item.text.data(), text.data(), text.size()); item.size = text.size(); item.durable = durable; ++count; return;
    }
    bool pop(Record& output)
    {
        if (!count) { return false; }
        output = items[first]; first = (first + 1) % Capacity; --count; return true;
    }
};
}
struct Logs::Implementation {
    std::mutex mutex;
    std::condition_variable work;
    Queue<kRoutineQueue> routine;
    Queue<kWarningQueue> warning;
    std::atomic<std::uint64_t> io_errors{0}, rejected{0};
    std::unique_ptr<RotatingSink> routine_sink, warning_sink;
    int lock_fd = -1, directory_fd = -1;
    pthread_t worker{};
    bool stopping = false, started = false, closed = false;

    ~Implementation()
    {
        shutdown();
        if (lock_fd >= 0) { ::close(lock_fd); }
        if (directory_fd >= 0) { ::close(directory_fd); }
        return;
    }
    static void* entry(void* object)
    {
        static_cast<Implementation*>(object)->run(); return nullptr;
    }
    void shutdown()
    {
        {
            std::lock_guard<std::mutex> guard(mutex);
            if (closed) { return; }
            closed = true; stopping = true;
        }
        work.notify_all();
        if (started) { ::pthread_join(worker, nullptr); started = false; }
        return;
    }
    void failed(std::unique_ptr<RotatingSink>& sink)
    {
        ++io_errors; sink.reset(); return;
    }
    void emit(std::unique_ptr<RotatingSink>& sink, const Record& record, bool flush)
    {
        if (!sink) { return; }
        try {
            sink->emit(std::string(record.text.data(), record.size));
            if (flush) { sink->flush(); }
        } catch (...) { failed(sink); }
        return;
    }
    void flush(std::unique_ptr<RotatingSink>& sink, bool durable)
    {
        if (sink) {
            try { if (durable) { sink->synchronize(); } else { sink->flush(); } }
            catch (...) { failed(sink); }
        }
        return;
    }
    void run()
    {
        auto next_flush = Clock::now() + kFlushInterval;
        auto last_sync = Clock::now() - kFlushInterval;
        bool sync_pending = false;
        for (;;) {
            Record routine_record, warning_record; bool got_routine = false, got_warning = false, done = false;
            {
                std::unique_lock<std::mutex> guard(mutex);
                work.wait_until(guard, next_flush, [this] { return stopping || routine.count || warning.count; });
                got_warning = warning.pop(warning_record); got_routine = routine.pop(routine_record);
                done = stopping && !routine.count && !warning.count;
            }
            if (got_warning) { emit(warning_sink, warning_record, true); sync_pending |= warning_record.durable; }
            if (got_routine) { emit(routine_sink, routine_record, false); }
            const auto now = Clock::now();
            if (now >= next_flush) { flush(routine_sink, false); next_flush = now + kFlushInterval; }
            if (sync_pending && now - last_sync >= kFlushInterval) {
                flush(warning_sink, true); sync_pending = false; last_sync = now;
            }
            if (done) { break; }
        }
        flush(routine_sink, true); flush(warning_sink, true); return;
    }
    bool enqueue(const std::string& text, bool is_warning, bool durable)
    {
        std::lock_guard<std::mutex> guard(mutex);
        if (closed || text.empty() || text.size() >= kRecordBytes || text.find_first_of("\r\n") != std::string::npos) {
            ++rejected; return false;
        }
        if (is_warning) { warning.push(text, durable); } else { routine.push(text, false); }
        work.notify_one(); return true;
    }
};
Logs::Logs(const Config& config, std::string header) : implementation_(new Implementation)
{
    auto& state = *implementation_;
    if (::mkdir(config.log_dir.c_str(), 0750) != 0 && errno != EEXIST) { throw std::runtime_error("cannot create log directory"); }
    state.directory_fd = ::open(config.log_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (state.directory_fd == -1) { throw std::runtime_error("cannot open log directory"); }
    state.lock_fd = ::open((config.log_dir + "/monitor.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0640);
    if (state.lock_fd == -1 || ::flock(state.lock_fd, LOCK_EX | LOCK_NB) != 0) { throw std::runtime_error("monitor already running or lock unavailable"); }
    struct stat lock_info{};
    if (::fstat(state.lock_fd, &lock_info) || !S_ISREG(lock_info.st_mode)) { throw std::runtime_error("invalid monitor lock file"); }
    state.routine_sink = std::make_unique<RotatingSink>(config.log_dir + "/monitor_routine.log", config.file_bytes, config.routine_files, header, state.directory_fd);
    state.warning_sink = std::make_unique<RotatingSink>(config.log_dir + "/monitor_warning.log", config.file_bytes, config.warning_files, header, state.directory_fd);
    // A bounded worker stack and queues; no spdlog global pool/registry or console sink.
    pthread_attr_t attributes;
    if (::pthread_attr_init(&attributes)) { throw std::runtime_error("pthread attributes failed"); }
    int error = ::pthread_attr_setstacksize(&attributes, kWorkerStack);
    if (!error) { error = ::pthread_create(&state.worker, &attributes, &Implementation::entry, &state); }
    ::pthread_attr_destroy(&attributes);
    if (error) { throw std::runtime_error("cannot start log worker"); }
    state.started = true;
}
Logs::~Logs() { close(); }
bool Logs::routine(const std::string& text) { return implementation_->enqueue(text, false, false); }
bool Logs::warning(const std::string& text, bool durable) { return implementation_->enqueue(text, true, durable); }
LogStats Logs::statistics() const
{
    auto& state = *implementation_;
    std::lock_guard<std::mutex> guard(state.mutex);
    return {state.routine.dropped, state.warning.dropped, state.io_errors.load(), state.rejected.load()};
}
void Logs::close() { if (implementation_) { implementation_->shutdown(); } return; }
}
