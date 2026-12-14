#pragma once
#include <cstdint>

// QNX SAT USER combined events; see docs/runbooks/deadlines.md.
namespace iris::deadline_wire {
constexpr unsigned release = 710, complete = 711;
constexpr std::uint32_t magic = 0x49444c31u; // IDL1
constexpr unsigned word_count = 6;
} // namespace iris::deadline_wire
