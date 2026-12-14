#include "../core/analysis.hpp"
#include <stdexcept>
#ifdef __QNX__
#include "deadline_wire.hpp"
#include <sys/trace.h>
#include <sys/traceparser.h>
#include <charconv>
#include <map>
#include <exception>
#include <string_view>

namespace iris::analysis {
namespace {
struct Kind {
    unsigned cls, code;
    const char *type;
    const char *state = "";
};
const Kind profile[] = {{_NTO_TRACE_CONTROL, _NTO_TRACE_CONTROLBUFFER, "BUFFER"},
                        {_NTO_TRACE_CONTROL, _NTO_TRACE_CONTROLBUFFEREND, "BUFFER_END"},
                        {_NTO_TRACE_CONTROL, _NTO_TRACE_CONTROLTIME, "CLOCK"},
                        {_NTO_TRACE_CONTROL, _NTO_TRACE_CONTROLDROPPED, "TRACE_GAP"},
                        {_NTO_TRACE_PROCESS, _NTO_TRACE_PROCCREATE, "PROCESS_CREATE"},
                        {_NTO_TRACE_PROCESS, _NTO_TRACE_PROCCREATE_NAME, "PROCESS_CREATE"},
                        {_NTO_TRACE_PROCESS, _NTO_TRACE_PROCDESTROY, "PROCESS_EXIT"},
                        {_NTO_TRACE_PROCESS, _NTO_TRACE_PROCDESTROY_NAME, "PROCESS_EXIT"},
                        {_NTO_TRACE_PROCESS, _NTO_TRACE_PROCTHREAD_NAME, "THREAD_NAME"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THCREATE, "THREAD_CREATE"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THDESTROY, "THREAD_EXIT"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THDEAD, "THREAD_STATE", "DEAD"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THRUNNING, "THREAD_STATE", "RUNNING"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THREADY, "THREAD_STATE", "READY"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THSTOPPED, "THREAD_STATE", "STOPPED"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THSEND, "THREAD_STATE", "SEND"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THRECEIVE, "THREAD_STATE", "RECEIVE"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THREPLY, "THREAD_STATE", "REPLY"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THWAITPAGE, "THREAD_STATE", "WAITPAGE"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THSIGSUSPEND, "THREAD_STATE", "SIGSUSPEND"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THSIGWAITINFO, "THREAD_STATE", "SIGWAITINFO"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THNANOSLEEP, "THREAD_STATE", "NANOSLEEP"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THMUTEX, "THREAD_STATE", "MUTEX"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THCONDVAR, "THREAD_STATE", "CONDVAR"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THJOIN, "THREAD_STATE", "JOIN"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THINTR, "THREAD_STATE", "INTR"},
                        {_NTO_TRACE_THREAD, _NTO_TRACE_THSEM, "THREAD_STATE", "SEM"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_SMSG, "IPC_SEND"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_RMSG, "IPC_RECEIVE"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_REPLY, "IPC_REPLY"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_ERROR, "IPC_ERROR"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_SPULSE, "IPC_PULSE", "SEND"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_RPULSE, "IPC_PULSE", "RECEIVE"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_SPULSE_EXE, "IPC_PULSE", "SEND"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_SPULSE_DIS, "IPC_PULSE", "SEND"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_SPULSE_DEA, "IPC_PULSE", "SEND"},
                        {_NTO_TRACE_COMM, _NTO_TRACE_COMM_SPULSE_UN, "IPC_PULSE", "SEND"},
                        {_NTO_TRACE_USER, 700, "IPC_SEND"},
                        {_NTO_TRACE_USER, 701, "IPC_RECEIVE"},
                        {_NTO_TRACE_USER, 702, "IPC_REPLY"},
                        {_NTO_TRACE_USER, deadline_wire::release, "TASK_RELEASE"},
                        {_NTO_TRACE_USER, deadline_wire::complete, "TASK_COMPLETE"}};
struct Cpu {
    Maybe sequence;
    std::optional<uint64_t> anchor;
};

// SAT 8.0 COMM events carry a scoped native key in word 0 and the peer pid in
// word 1. The key scope depends on the opcode: rcvid for messages, tid for
// reply/error, scoid for pulses. None of them identify the event owner.
const char *comm_scope(unsigned code) {
    switch (code) {
    case _NTO_TRACE_COMM_SMSG:
    case _NTO_TRACE_COMM_RMSG:
        return "rcvid";
    case _NTO_TRACE_COMM_REPLY:
    case _NTO_TRACE_COMM_ERROR:
        return "tid";
    case _NTO_TRACE_COMM_SPULSE:
    case _NTO_TRACE_COMM_RPULSE:
    case _NTO_TRACE_COMM_SPULSE_EXE:
    case _NTO_TRACE_COMM_SPULSE_DIS:
    case _NTO_TRACE_COMM_SPULSE_DEA:
    case _NTO_TRACE_COMM_SPULSE_UN:
        return "scoid";
    default:
        return "";
    }
}
struct Parser {
    Events events;
    uint64_t hz = 0;
    std::map<unsigned, Cpu> cpus;
    std::exception_ptr error;
    unsigned buffers = 0, ends = 0;
};
struct Callback {
    Parser &parser;
    const Kind &kind;
};

std::string_view attribute(traceparser_state *p, info_modes_t key) {
    unsigned len = 0;
    auto *data = static_cast<const char *>(traceparser_get_info(p, key, &len));
    if (!data || !len) throw std::runtime_error("missing SAT header field");
    if (!data[len - 1]) --len;
    return {data, len};
}

int observe(traceparser_state *handle, void *data, unsigned header, unsigned low, unsigned *words,
            unsigned n) {
    auto &callback = *static_cast<Callback *>(data);
    auto &p = callback.parser;
    if (p.error) return 0;
    try {
        if (!p.hz) {
            if (attribute(handle, _TRACEPARSER_INFO_VER_MAJOR) != "2" ||
                attribute(handle, _TRACEPARSER_INFO_VER_MINOR) != "01")
                throw std::runtime_error("unsupported SAT format");
            auto rate = attribute(handle, _TRACEPARSER_INFO_CYCLES_PER_SEC);
            auto r = std::from_chars(rate.data(), rate.data() + rate.size(), p.hz);
            if (r.ec != std::errc{} || r.ptr != rate.data() + rate.size() || !p.hz)
                throw std::runtime_error("invalid SAT clock frequency");
        }
        auto &kind = callback.kind;
        Event e;
        e.index = p.events.size();
        e.type = kind.type;
        e.state = kind.state;
        e.cpu = _NTO_TRACE_GETCPU(header);
        e.header = header;
        e.low_cycles = low;
        auto &cpu = p.cpus[e.cpu];
        const bool task = kind.cls == _NTO_TRACE_USER &&
                          (kind.code == deadline_wire::release || kind.code == deadline_wire::complete);
        if (!task && n < (e.type == "TRACE_GAP" ? 1u : 2u)) throw std::runtime_error("short SAT record");
        if (e.type == "BUFFER") {
            ++p.buffers;
            e.native_key = words[0];
            if (cpu.sequence && unsigned(*cpu.sequence + 1) != words[0]) e.type = "TRACE_GAP";
            cpu.sequence = words[0];
            // SAT 2.01 emits TIME immediately before BUFFER on QNX 8.
            // Keep that calibration for the data following this boundary.
        } else if (e.type == "BUFFER_END")
            ++p.ends;
        else if (e.type == "CLOCK")
            cpu.anchor = (uint64_t(words[0]) << 32) | words[1];
        else if (e.type == "TRACE_GAP") {
            e.native_key = words[0];
            cpu.anchor.reset();
        } else if (kind.cls == _NTO_TRACE_PROCESS) {
            // PROCCREATE/PROCDESTROY carry ppid,pid; PROCTHREAD_NAME carries
            // pid,tid,name. The trailing name words are not decoded.
            if (kind.code == _NTO_TRACE_PROCTHREAD_NAME) {
                e.pid = words[0];
                e.tid = words[1];
            } else
                e.pid = words[1];
        } else if (kind.cls == _NTO_TRACE_THREAD) {
            e.pid = words[0];
            e.tid = words[1];
        } else if (task) {
            bool release = kind.code == deadline_wire::release;
            if (n == deadline_wire::word_count && words[0] == deadline_wire::magic &&
                words[5] == ~deadline_wire::magic &&
                (release ? (words[4] <= 0x7fffffffu && (words[3] || words[4])) : (!words[3] && !words[4]))) {
                e.task_id = words[1];
                e.job_id = words[2];
                if (release) e.relative_deadline_ns = (int64_t(words[4]) << 32) | words[3];
            } else {
                e.type = "USER_MARKER";
            }
        } else if (kind.cls == _NTO_TRACE_USER) {
            if (words[0] == 0x49524953)
                e.correlation = "marker-" + std::to_string(words[1]);
            else
                e.type = "USER_MARKER";
        } else {
            // COMM word 1 is the peer pid, not the event owner. The owner is
            // inferred later from the thread running on this CPU.
            e.native_key = words[0];
            e.native_scope = comm_scope(kind.code);
            if (!e.native_scope.empty()) e.peer = words[1];
        }
        if (cpu.anchor) {
            // Choose the closest epoch to the buffer's time marker. Combined
            // events may precede the marker, including across a 32-bit rollover.
            auto delta = int64_t(uint32_t(low - uint32_t(*cpu.anchor)));
            if (delta >= (int64_t(1) << 31)) delta -= (int64_t(1) << 32);
            if (delta >= 0 || *cpu.anchor >= uint64_t(-delta)) {
                auto cycles = *cpu.anchor + delta;
                e.ns = nanoseconds(cycles, p.hz);
                if (cycles > *cpu.anchor) cpu.anchor = cycles;
            }
        }
        if (p.events.size() >= 300000) throw std::runtime_error("SAT event limit exceeded");
        p.events.push_back(std::move(e));
    } catch (...) {
        p.error = std::current_exception();
    }
    return 0;
}
} // namespace
Events decode_native(const fs::path &file) {
    auto *handle = traceparser_init(nullptr);
    if (!handle) throw std::runtime_error("cannot initialize SAT parser");
    struct Close {
        traceparser_state *&p;
        ~Close() { traceparser_destroy(&p); }
    } close{handle};
    Parser parser;
    std::vector<Callback> callbacks;
    callbacks.reserve(std::size(profile));
    for (auto &kind : profile) {
        callbacks.push_back({parser, kind});
        if (traceparser_cs(handle, &callbacks.back(), observe, kind.cls, kind.code) == -1)
            throw std::runtime_error("cannot register SAT event");
    }
    int rc = traceparser(handle, nullptr, file.c_str());
    if (parser.error) std::rethrow_exception(parser.error);
    if (rc || !parser.buffers || parser.buffers != parser.ends)
        throw std::runtime_error("incomplete SAT trace");
    return std::move(parser.events);
}
} // namespace iris::analysis
#else
namespace iris::analysis {
Events decode_native(const fs::path &) { throw std::runtime_error("native SAT decoding requires QNX"); }
} // namespace iris::analysis
#endif
