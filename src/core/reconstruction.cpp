#include "analysis.hpp"
#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace iris::analysis {
Number nanoseconds(std::uint64_t cycles, std::uint64_t hz) {
    if (!hz) throw std::runtime_error("missing trace clock calibration");
    auto result = static_cast<__uint128_t>(cycles) * 1000000000 / hz;
    if (result > std::numeric_limits<Number>::max()) throw std::runtime_error("trace clock overflow");
    return static_cast<Number>(result);
}

namespace {
struct Thread {
    Number instance;
    Number pid = 0, tid = 0;
    const Event *state = nullptr;
};

struct Job {
    const Event *release = nullptr, *complete = nullptr;
    size_t release_segment = 0, complete_segment = 0;
    bool duplicate = false;
};

Derived deadline(const Job &job, const Event *horizon) {
    auto *r = job.release, *c = job.complete;
    Maybe absolute, lateness, endpoint;
    std::string status = "indeterminate";
    if (r && r->ns && *r->ns >= 0 && r->relative_deadline_ns && *r->relative_deadline_ns > 0 &&
        *r->ns <= std::numeric_limits<Number>::max() - *r->relative_deadline_ns && !job.duplicate) {
        absolute = *r->ns + *r->relative_deadline_ns;
        if (c && job.release_segment == job.complete_segment && c->ns >= r->ns) {
            endpoint = c->index;
            lateness = std::max<Number>(0, *c->ns - *absolute);
            status = *lateness ? "late" : "on_time";
        } else if (!c && horizon && horizon->ns > absolute) {
            endpoint = horizon->index;
            status = "open_violation";
        }
    }
    auto number = [](Maybe v) { return v ? std::to_string(*v) : "null"; };
    return {(r ? r : c)->index, endpoint, "deadline", "{\"status\":\"" + status +
            "\",\"absolute_deadline_ns\":" + number(absolute) + ",\"lateness_ns\":" + number(lateness) + "}"};
}

void segment(Events &events, std::vector<size_t> &order, Timeline &result) {
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
        return std::tie(events[a].ns, events[a].index) < std::tie(events[b].ns, events[b].index);
    });
    std::map<Number, Number> processes;
    std::map<std::pair<Number, Number>, Thread> threads;
    std::map<std::string, std::vector<const Event *>> messages;
    std::map<unsigned, Thread *> running;
    auto finish = [&](Thread &t, const Event *next) {
        if (!t.state) return;
        const auto &before = *t.state;
        // The last state alone supplies no end boundary. Equal times on different
        // CPUs also cannot establish ordering.
        bool known = next && before.ns < next->ns;
        result.findings.push_back({before.index, next ? Maybe(next->index) : Maybe{}, "schedule",
                                   known ? before.state : "UNKNOWN"});
        if (before.state == "RUNNING") {
            result.findings.push_back({before.index, next ? Maybe(next->index) : Maybe{}, "cpu",
                                       known ? "RUNNING" : "UNKNOWN"});
            running.erase(before.cpu);
        }
        t.state = nullptr;
    };
    for (auto pos : order) {
        auto &e = events[pos];
        // COMM and USER IPC events do not carry their owner pid/tid. SAT
        // guidance is to infer it from the thread running on the event CPU.
        // That inference only holds where the running thread is the actor:
        // send-side messages and pulses, replies, and USER markers emitted by
        // the thread itself. Receive-side COMM events are emitted while the
        // kernel unblocks the peer, so the running thread is not provably the
        // receiver and those events stay unattributed.
        if (!e.pid && e.type.rfind("IPC_", 0) == 0) {
            auto run = running.find(e.cpu);
            bool actor = !e.correlation.empty() || e.type == "IPC_SEND" ||
                         e.type == "IPC_REPLY" || (e.type == "IPC_PULSE" && e.state == "SEND");
            if (actor && run != running.end()) {
                e.pid = run->second->pid;
                e.tid = run->second->tid;
            }
        }
        if (e.type == "IPC_PULSE")
            result.findings.push_back({e.index, {}, "ipc", "pulse"});
        else if (e.type.rfind("IPC_", 0) == 0) {
            if (e.correlation.empty())
                result.findings.push_back({e.index, {}, "ipc", "incomplete"});
            else
                messages[e.correlation].push_back(&e);
        }
        if (!e.pid) continue;
        const Number pid = *e.pid;
        if (e.type == "PROCESS_CREATE" || e.type == "PROCESS_EXIT") {
            for (auto it = threads.lower_bound({pid, -1});
                 it != threads.end() && it->first.first == pid;) {
                finish(it->second, e.type == "PROCESS_EXIT" ? &e : nullptr);
                it = threads.erase(it);
            }
            if (e.type == "PROCESS_CREATE") processes.erase(pid);
        }
        auto proc = processes.emplace(pid, e.index).first;
        result.instances[pos].process = proc->second;
        if (e.type == "PROCESS_EXIT") processes.erase(proc);
        if (!e.tid) continue;
        auto key = std::make_pair(pid, *e.tid);
        auto it = threads.find(key);
        if (e.type == "THREAD_CREATE" && it != threads.end()) {
            finish(it->second, nullptr);
            threads.erase(it);
        }
        auto &t = threads.emplace(key, Thread{e.index, pid, *e.tid}).first->second;
        result.instances[pos].thread = t.instance;
        if (e.type == "THREAD_STATE" || e.type == "THREAD_EXIT") {
            if (!t.state && e.type == "THREAD_STATE")
                result.findings.push_back({e.index, {}, "schedule_start", "UNKNOWN"});
            finish(t, &e);
            if (e.type == "THREAD_EXIT")
                threads.erase(key);
            else {
                if (e.state == "RUNNING") {
                    auto previous = running.find(e.cpu);
                    if (previous != running.end()) finish(*previous->second, &e);
                    running[e.cpu] = &t;
                }
                t.state = &e;
            }
        }
    }
    for (auto &item : threads)
        finish(item.second, nullptr);
    for (const auto &item : messages) {
        const auto &group = item.second;
        std::set<std::string> kinds;
        for (auto *e : group)
            kinds.insert(e->type);
        bool matched = group.size() == 3 && group[0]->type == "IPC_SEND" &&
                       group[1]->type == "IPC_RECEIVE" && group[2]->type == "IPC_REPLY" &&
                       group[0]->ns < group[1]->ns && group[1]->ns < group[2]->ns;
        if (matched) {
            result.findings.push_back({group[0]->index, group[1]->index, "ipc_request", "matched"});
            result.findings.push_back({group[1]->index, group[2]->index, "ipc_reply", "matched"});
        } else {
            for (auto *e : group)
                result.findings.push_back(
                    {e->index, {}, "ipc", kinds.size() < group.size() ? "ambiguous" : "incomplete"});
        }
    }
    order.clear();
}
} // namespace

Timeline reconstruct(Events &events) {
    Timeline result;
    result.instances.resize(events.size());
    std::vector<size_t> order;
    std::map<std::pair<Number, Number>, Job> jobs;
    std::vector<const Event *> horizons{nullptr}; // last calibrated observation in each continuous segment
    // Split at source gaps before sorting. Late callbacks can reorder observations
    // within a continuous segment, never bridge missing evidence.
    for (size_t i = 0; i < events.size(); ++i) {
        const auto &e = events[i];
        if (e.type == "BUFFER" || e.type == "BUFFER_END" || e.type == "CLOCK") continue;
        if (e.task_id && e.job_id && (e.type == "TASK_RELEASE" || e.type == "TASK_COMPLETE")) {
            auto &job = jobs[{*e.task_id, *e.job_id}];
            bool release = e.type == "TASK_RELEASE";
            auto &marker = release ? job.release : job.complete;
            if (marker) job.duplicate = true;
            else {
                marker = &e;
                (release ? job.release_segment : job.complete_segment) = horizons.size() - 1;
            }
        }
        if (e.type == "TRACE_GAP" || !e.ns) {
            segment(events, order, result);
            result.findings.push_back({e.index, {}, "coverage", "UNKNOWN"});
            horizons.push_back(nullptr);
        } else {
            order.push_back(i);
            auto &last = horizons.back();
            if (!last || e.ns > last->ns) last = &e;
        }
    }
    segment(events, order, result);
    for (const auto &entry : jobs)
        result.findings.push_back(deadline(entry.second, horizons[entry.second.release_segment]));
    return result;
}
} // namespace iris::analysis
