#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace iris {
namespace fs = std::filesystem;

struct Capture {
    fs::path stage;
    std::uintmax_t limit;
    std::int64_t armed_ns{};
    std::int64_t triggered_ns{};
    std::int64_t trigger_unix_seconds{};
    std::int64_t stopped_ns{};
    std::int64_t previous_stop_ns{};
    unsigned pre_target{};
    unsigned manual_signals{};
    int child_pid{};
    int wait_status{};
    std::uint64_t missed_triggers{};
};

Capture reserve_capture(const fs::path& spool, std::uintmax_t quota);
void seal(const Capture& capture);
}
