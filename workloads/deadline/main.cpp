#include "../../src/parser/deadline_wire.hpp"
#include <chrono>
#include <cstdio>
#include <string_view>
#include <sys/neutrino.h>
#include <sys/trace.h>
#include <thread>

namespace wire = iris::deadline_wire;

static bool mark(unsigned code, std::uint32_t job, std::uint64_t deadline = 0) {
    const std::uint32_t words[wire::word_count] = {
        wire::magic, 42, job, std::uint32_t(deadline), std::uint32_t(deadline >> 32), ~wire::magic};
    if (trace_logb(code, words, sizeof(words)) == 0) return true;
    std::perror("trace_logb");
    return false;
}

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--invalid-markers") {
        // Test-only: a short record, a foreign magic, and two invalid deadlines.
        const std::uint32_t foreign[] = {0, 42, 3, 1, 0, ~wire::magic};
        if (trace_logi(wire::release, wire::magic, 42) == -1 ||
            trace_logb(wire::release, foreign, sizeof(foreign)) == -1) {
            std::perror("trace_log");
            return 1;
        }
        return mark(wire::release, 3, 1ULL << 63) && mark(wire::complete, 3, 1) ? 0 : 1;
    }
    if (argc != 1) {
        std::fputs("usage: iris-deadline-workload [--invalid-markers]\n", stderr);
        return 2;
    }
    if (!mark(wire::release, 1, 5000000000ULL) || !mark(wire::complete, 1)) return 1;
    if (!mark(wire::release, 2, 1000000)) return 1;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return mark(wire::complete, 2) ? 0 : 1;
}
