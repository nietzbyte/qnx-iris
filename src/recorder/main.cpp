#include "spool.hpp"
#include "options.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <future>
#include <iostream>
#include <optional>
#include <spawn.h>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using iris::Options;

// A signal can arrive on the exporter thread as well as on the supervisor.
static_assert(std::atomic<unsigned>::is_always_lock_free);
std::atomic<unsigned> stopping{0};
std::atomic<unsigned> signals_seen{0};

void on_signal(int signal) {
    if (signal == SIGUSR1)
        signals_seen.fetch_add(1, std::memory_order_relaxed);
    else
        stopping.store(1, std::memory_order_relaxed);
}

std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch()).count();
}

class Owner {
    int fd_;
public:
    Owner() {
        fd_ = open("/tmp/iris-recorder.lock", O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "owner lock");
        struct flock lock{};
        lock.l_type = F_WRLCK;
        lock.l_whence = SEEK_SET;
        if (fcntl(fd_, F_SETLK, &lock) == -1) {
            int error = errno;
            close(fd_);
            throw std::system_error(error, std::generic_category(), "acquire recorder ownership");
        }
    }
    ~Owner() { close(fd_); }
};

pid_t launch(char* const args[]) {
    pid_t pid;
    int err = posix_spawn(&pid, args[0], nullptr, nullptr, args, environ);
    if (err) throw std::system_error(err, std::generic_category(), args[0]);
    return pid;
}

std::optional<int> poll_exit(pid_t& pid) {
    if (pid <= 0) return {};
    int status;
    auto result = waitpid(pid, &status, WNOHANG);
    if (!result || (result < 0 && errno == EINTR)) return {};
    if (result < 0) throw std::system_error(errno, std::generic_category(), "waitpid");
    pid = -1;
    return status;
}

class Collector {
public:
    pid_t pid = -1;

    void start(const Options& o, const iris::Capture& c) {
        std::vector<std::string> args{o.logger, "-r", "-F1", "-F2", "-F7", "-S",
                                      std::to_string(c.limit), "-f", (c.stage / "trace.kev").string()};
        std::vector<char*> raw;
        for (auto& arg : args) raw.push_back(arg.data());
        raw.push_back(nullptr);
        pid = launch(raw.data());
    }
    ~Collector() {
        if (pid <= 0) return;
        kill(pid, SIGKILL);
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
};

void export_capture(iris::Capture c) {
    for (unsigned attempt = 1; ; ++attempt) {
        try {
            iris::seal(c);
            return;
        } catch (const std::exception& e) {
            std::cerr << "state=Degraded export_attempt=" << attempt << " error=" << e.what() << '\n';
            if (attempt == 3) throw;
            std::this_thread::sleep_for(250ms * attempt);
        }
    }
}

enum class State { Idle, Starting, Armed, Triggered, Finalizing, Exporting, Degraded };

int record(const Options& o) {
    Owner owner;
    Collector collector;
    iris::Capture capture{};
    State state = State::Idle;
    pid_t child = -1;
    bool launched = false;
    std::future<void> export_job;
    Clock::time_point deadline{};
    unsigned observed = 0;
    std::int64_t previous_stop = 0;
    std::uint64_t missed = 0;

    auto degrade = [&](const std::string& reason) {
        state = State::Degraded;
        deadline = Clock::now() + 2s;
        std::cerr << "state=Degraded gap=true missed_triggers=" << missed << " error=" << reason << '\n';
    };

    while (true) {
        auto now = Clock::now();
        if (state == State::Degraded && now >= deadline) state = State::Idle;
        if (state == State::Idle && !stopping) {
            try {
                capture = iris::reserve_capture(o.spool, std::uintmax_t(o.quota_mib) << 20);
                try { collector.start(o, capture); }
                catch (...) { iris::fs::remove(capture.stage); throw; }
                state = State::Starting;
                deadline = now + 3s;
            } catch (const std::exception& e) { degrade(e.what()); }
        }

        if (auto status = poll_exit(collector.pid)) {
            if (state == State::Finalizing && WIFEXITED(*status) && WEXITSTATUS(*status) == 0) {
                if (capture.triggered_ns) {
                    state = State::Exporting;
                    std::cout << "state=Exporting stage=" << capture.stage << std::endl;
                    export_job = std::async(std::launch::async, export_capture, capture);
                } else {
                    iris::fs::remove_all(capture.stage);
                    state = State::Idle;
                }
            } else {
                if (capture.triggered_ns) ++missed;
                previous_stop = now_ns();
                degrade("collector exited; partial capture retained at " + capture.stage.string());
            }
        }

        if (state == State::Starting) {
            std::error_code error;
            auto size = iris::fs::file_size(capture.stage / "trace.kev", error);
            if (!error && size > 0) {
                capture.armed_ns = now_ns();
                capture.previous_stop_ns = previous_stop;
                capture.pre_target = o.pre_target;
                state = State::Armed;
                std::cout << "state=Armed pid=" << getpid() << " armed_ns=" << capture.armed_ns
                          << " previous_stop_ns=" << previous_stop << std::endl;
            } else if (now >= deadline) {
                kill(collector.pid, SIGKILL);
            }
        }
        if (o.workload && !launched && !stopping &&
            (state == State::Armed || state == State::Degraded)) {
            child = launch(o.workload);
            launched = true;
        }

        auto child_id = child;
        auto status = poll_exit(child);
        bool signaled = status && WIFSIGNALED(*status);
        bool crash = o.crash && signaled;
        if (status) {
            std::cout << "child=" << child_id << " kind=" << (signaled ? "abnormal_exit" : "normal_exit")
                      << " wait_status=" << *status;
            if (WIFEXITED(*status)) std::cout << " exit_code=" << WEXITSTATUS(*status);
            std::cout << std::endl;
        }
        unsigned current = signals_seen.load(std::memory_order_relaxed);
        unsigned manual = current - observed;
        observed = current;
        if (!o.manual) manual = 0;
        if (manual || crash) {
            if (state == State::Armed || state == State::Triggered) {
                capture.manual_signals += manual;
                if (crash) { capture.child_pid = child_id; capture.wait_status = *status; }
                if (state == State::Armed) {
                    state = State::Triggered;
                    capture.triggered_ns = now_ns();
                    capture.trigger_unix_seconds = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
                    deadline = now + std::chrono::seconds(o.post_seconds);
                    std::cout << "state=Triggered manual=" << manual << " crash=" << crash << std::endl;
                }
            } else {
                missed += manual + unsigned(crash);
                std::cerr << "gap=true missed_triggers=" << missed << '\n';
            }
        }

        if ((state == State::Triggered && (stopping || now >= deadline)) ||
            (stopping && (state == State::Armed || state == State::Starting))) {
            capture.stopped_ns = previous_stop = now_ns();
            capture.missed_triggers = missed;
            kill(collector.pid, SIGINT);
            state = State::Finalizing;
            deadline = now + 5s;
            std::cout << "state=Finalizing" << std::endl;
        } else if (state == State::Finalizing && now >= deadline && collector.pid > 0) {
            kill(collector.pid, SIGKILL);
        }
        if (state == State::Exporting && export_job.wait_for(0s) == std::future_status::ready) {
            try {
                export_job.get();
                std::cout << "sealed=true" << std::endl;
                state = State::Idle;
            } catch (const std::exception& e) {
                ++missed;
                degrade(e.what());
            }
        }
        if (stopping && (state == State::Idle || state == State::Degraded))
            return state == State::Idle ? 0 : 1;
        std::this_thread::sleep_for(20ms);
    }
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--help") {
            std::cout << "iris-recorder [--config FILE] [--spool DIR] [--tracelogger PATH] [--quota-mib N] "
                         "[--post-seconds N] [-- /absolute/workload args...]\n"
                         "SIGUSR1 triggers capture; SIGTERM stops the recorder.\n";
            return 0;
        }
        auto config = iris::options(argc, argv);
        struct sigaction action{};
        sigemptyset(&action.sa_mask);
        action.sa_handler = on_signal;
        for (int sig : {SIGUSR1, SIGTERM, SIGINT})
            if (sigaction(sig, &action, nullptr) == -1)
                throw std::system_error(errno, std::generic_category(), "sigaction");
        return record(config);
    } catch (const std::exception& e) {
        std::cerr << "iris-recorder: " << e.what() << '\n';
        return 1;
    }
}
