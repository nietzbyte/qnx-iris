#include "client.hpp"

#define NCURSES_NOMACROS
#include <ncurses.h>
#include <sqlite3.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
using iris::client::Client;
using iris::client::Request;
using iris::client::Source;
namespace ipc = iris::ipc;
using Ns = std::int64_t;
using Wide = __int128_t;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

class Profile {
    struct Snapshot { Clock::time_point wall; std::int64_t cpu_us; };
    std::optional<Snapshot> idle;
    std::int64_t idle_ns = 0, idle_cpu_us = 0;
    std::vector<std::int64_t> frames;

    static std::optional<Snapshot> snapshot() {
        struct rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) != 0) return std::nullopt;
        const auto us = [](const timeval &t) { return std::int64_t(t.tv_sec) * 1000000 + t.tv_usec; };
        return Snapshot{Clock::now(), us(usage.ru_utime) + us(usage.ru_stime)};
    }
    static auto ns(Clock::duration d) { return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count(); }

public:
    Profile() { frames.reserve(4096); }
    void rendered(Clock::time_point start, bool idle_frame) {
        if (frames.size() < 4096) frames.push_back(ns(Clock::now() - start));
        if (idle_frame && !idle) idle = snapshot();
    }
    void input() {
        if (!idle) return;
        if (auto end = snapshot(); end && ns(end->wall - idle->wall) > idle_ns) {
            idle_ns = ns(end->wall - idle->wall);
            idle_cpu_us = end->cpu_us - idle->cpu_us;
        }
        idle.reset();
    }
    void report() const {
        std::cerr << "IRIS_TUI_PROFILE {\"idle_ns\":" << idle_ns << ",\"idle_cpu_us\":" << idle_cpu_us
                  << ",\"render_ns\":[";
        for (std::size_t i = 0; i < frames.size(); ++i) {
            if (i) std::cerr << ',';
            std::cerr << frames[i];
        }
        std::cerr << "]}\n";
    }
};

volatile std::sig_atomic_t stopped = 0;
void stop(int) { stopped = 1; }

enum class Tone { normal, accent, good, warning, selection, quiet, run, ready, blocked, exit, panel, gap };
bool palette = false, block_palette = false, gap_palette = false;

class Terminal {
public:
    Terminal() {
        if (!initscr()) throw std::runtime_error("cannot initialize terminal");
        if (cbreak() == ERR || noecho() == ERR || keypad(stdscr, TRUE) == ERR) {
            endwin();
            throw std::runtime_error("cannot configure terminal");
        }
        curs_set(0);
        if (!std::getenv("NO_COLOR") && has_colors() && start_color() != ERR && COLORS >= 8 && COLOR_PAIRS >= 5) {
            const short bg = use_default_colors() == OK ? -1 : COLOR_BLACK;
            palette = init_pair(1, COLOR_CYAN, bg) == OK && init_pair(2, COLOR_GREEN, bg) == OK &&
                init_pair(3, COLOR_YELLOW, bg) == OK && init_pair(4, COLOR_BLACK, COLOR_CYAN) == OK;
            block_palette = palette && COLOR_PAIRS >= 10 && init_pair(5, COLOR_BLACK, COLOR_GREEN) == OK &&
                init_pair(6, COLOR_WHITE, COLOR_BLUE) == OK && init_pair(7, COLOR_BLACK, COLOR_YELLOW) == OK &&
                init_pair(8, COLOR_WHITE, COLOR_RED) == OK && init_pair(9, COLOR_WHITE, COLOR_BLUE) == OK;
            gap_palette = palette && COLOR_PAIRS >= 11 && init_pair(10, COLOR_MAGENTA, bg) == OK;
        }
    }
    ~Terminal() { endwin(); }
    Terminal(const Terminal &) = delete;
    Terminal &operator=(const Terminal &) = delete;
};

std::string ascii(std::string_view text, std::size_t width) {
    std::string out;
    for (unsigned char c : text.substr(0, width))
        out += c >= 32 && c <= 126 ? static_cast<char>(c) : '?';
    return out;
}

struct Field {
    std::string text;
    std::optional<Ns> number;
};
using Object = std::map<std::string, Field, std::less<>>;

std::string_view text(const Object &obj, std::string_view key) {
    auto it = obj.find(key);
    return it == obj.end() ? std::string_view{} : it->second.text;
}

std::optional<Ns> number(const Object &obj, std::string_view key) {
    auto it = obj.find(key);
    return it == obj.end() ? std::nullopt : it->second.number;
}

std::string label(const Object &obj, std::string_view key) {
    auto s = text(obj, key);
    return s.empty() ? "-" : std::string(s);
}

std::string cell(std::string_view value, std::size_t size, bool right = false) {
    auto out = ascii(value, size);
    if (value.size() > size && !out.empty()) out.back() = '~';
    auto pad = std::string(size - out.size(), ' ');
    return right ? pad + out : out + pad;
}

std::string relative_time(Wide offset) {
    const bool negative = offset < 0;
    const auto magnitude = negative ? -offset : offset;
    auto unit = magnitude >= 1000000000 ? 1000000000 : magnitude >= 1000000 ? 1000000 :
        magnitude >= 1000 ? 1000 : 1;
    std::string out = (negative ? "-" : "+") + std::to_string(static_cast<std::uint64_t>(magnitude / unit));
    auto fraction = static_cast<unsigned>(magnitude % unit * 1000 / unit);
    if (fraction) {
        auto digits = std::to_string(fraction + 1000).substr(1);
        digits.erase(digits.find_last_not_of('0') + 1);
        out += '.' + digits;
    }
    return out + (unit == 1000000000 ? "s" : unit == 1000000 ? "ms" : unit == 1000 ? "us" : "ns");
}

// All JSON decoding, including exact int64 extraction, stays on the worker.
class Json {
    struct Close { void operator()(sqlite3 *db) const { sqlite3_close(db); } };
    struct Finalize { void operator()(sqlite3_stmt *s) const { sqlite3_finalize(s); } };
    std::unique_ptr<sqlite3, Close> db;
public:
    Json() {
        sqlite3 *raw = nullptr;
        int rc = sqlite3_open(":memory:", &raw);
        db.reset(raw);
        if (rc != SQLITE_OK) throw std::runtime_error("cannot initialize JSON decoder");
    }

    std::vector<Object> read(const std::string &body, const char *path, bool array = false) {
        const char *sql = array ?
            "SELECT r.key,j.key,j.type,j.value FROM json_each(?1,?2) r,"
            " json_each(r.value) j ORDER BY r.key" :
            "SELECT 0,key,type,value FROM json_each(?1,?2)";
        sqlite3_stmt *raw = nullptr;
        int rc = sqlite3_prepare_v2(db.get(), sql, -1, &raw, nullptr);
        std::unique_ptr<sqlite3_stmt, Finalize> stmt(raw);
        if (rc != SQLITE_OK || body.size() > 16 * 1024 * 1024 ||
            sqlite3_bind_text(raw, 1, body.data(), static_cast<int>(body.size()), SQLITE_STATIC) != SQLITE_OK ||
            sqlite3_bind_text(raw, 2, path, -1, SQLITE_STATIC) != SQLITE_OK)
            throw std::runtime_error("cannot decode service response");
        auto string = [&](int col) {
            auto p = sqlite3_column_text(raw, col);
            return p ? std::string(reinterpret_cast<const char *>(p), sqlite3_column_bytes(raw, col)) : std::string{};
        };
        std::vector<Object> result;
        Ns previous = -1;
        while ((rc = sqlite3_step(raw)) == SQLITE_ROW) {
            auto index = sqlite3_column_int64(raw, 0);
            if (index != previous) {
                result.emplace_back();
                previous = index;
            }
            if (sqlite3_column_type(raw, 1) == SQLITE_NULL || sqlite3_column_type(raw, 3) == SQLITE_NULL)
                continue;
            // Read the storage class before asking SQLite for the text representation.
            std::optional<Ns> n;
            if (string(2) == "integer" && sqlite3_column_type(raw, 3) == SQLITE_INTEGER)
                n = sqlite3_column_int64(raw, 3);
            result.back().emplace(string(1), Field{string(3), n});
        }
        if (rc != SQLITE_DONE) throw std::runtime_error("invalid service JSON");
        return result;
    }

    Object object(const std::string &body, const char *path = "$") {
        auto objects = read(body, path);
        return objects.empty() ? Object{} : std::move(objects.front());
    }
};

enum class Screen { overview, incidents, timeline, messages, reconstruction, source };
struct Range { Ns first, last; };
struct Cursor {
    std::string id;
    std::optional<Ns> ts, seq;
    explicit operator bool() const { return !id.empty() || (ts && seq); }
    bool operator==(const Cursor &other) const { return id == other.id && ts == other.ts && seq == other.seq; }
};

struct Job {
    std::uint64_t generation = 0;
    Screen screen = Screen::overview;
    Request request;
    Cursor cursor;
    std::optional<Range> extent;
    bool tail = false;
    bool raw = false;
};

struct StoryLine {
    std::string text, reference;
    StoryLine(const char *line) : text(line) {}
    StoryLine(std::string line, std::string ref = {}) : text(std::move(line)), reference(std::move(ref)) {}
};

struct View {
    std::uint64_t generation = 0;
    Object summary;
    std::vector<Object> rows;
    std::vector<StoryLine> story;
    Cursor cursor, next;
    std::vector<Cursor> back;
    std::optional<Range> extent;
    std::string error;
};

constexpr std::size_t history_limit = 64;
void remember(std::vector<Cursor> &history, const Cursor &cursor) {
    if (history.size() == history_limit) history.erase(history.begin());
    history.push_back(cursor);
}

std::optional<Ns> timestamp(const Object &object, std::string_view key) {
    auto raw = text(object, key);
    if (raw.empty()) return std::nullopt;
    Ns value;
    auto end = raw.data() + raw.size();
    auto parsed = std::from_chars(raw.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end ? std::optional<Ns>{value} : std::nullopt;
}

std::vector<StoryLine> explain(Json &json, const std::string &body) {
    auto summary = json.object(body), capture = json.object(body, "$.capture");
    auto first = timestamp(capture, "first_sat_ns");
    const auto when = [&](const Object &event, const char *key) {
        auto ts = timestamp(event, key);
        return ts && first ? relative_time(static_cast<Wide>(*ts) - *first) : std::string("Time unknown");
    };
    const auto duration = [](const Object &event, const char *key) {
        auto ns = timestamp(event, key);
        return ns && *ns >= 0 ? relative_time(*ns).substr(1) : std::string("unknown");
    };
    std::vector<StoryLine> lines{"#01  What happened"};
    const auto refs = [&](const Object &finding) { return json.object(label(finding, "evidence_ids")); };
    auto findings = json.read(body, "$.findings", true);
    auto crash = std::find_if(findings.begin(), findings.end(), [](const Object &f) {
        return text(f, "rule") == "abnormal_exit";
    });
    const bool demo = text(summary, "demo") == "1";
    const bool deadline_demo = demo && text(summary, "demo_scenario") == "deadline_miss";
    auto late = std::find_if(findings.begin(), findings.end(), [&](const Object &f) {
        return deadline_demo && text(f, "rule") == "deadline_violation" &&
            text(json.object(label(f, "details")), "status") == "late";
    });
    if (deadline_demo) {
        lines.emplace_back("Demo recording: Missed deadline (controlled lab test).");
        if (late != findings.end()) {
            auto details = json.object(label(*late, "details"));
            auto links = refs(*late);
            lines.push_back("A job finished " + duration(details, "lateness_ns") + " after its deadline.");
            lines.emplace_back(when(*late, "first_evidence_ns") + "  The job was released.",
                               std::string(text(links, "0")));
            lines.push_back(when(details, "absolute_deadline_ns") + "  The deadline passed.");
            lines.emplace_back(when(details, "completion_ns") + "  The job finished.",
                               std::string(text(links, "1")));
        } else lines.emplace_back("This analysis did not find a completed job that missed its deadline.");
        lines.emplace_back("Known test setup: the program deliberately waited 20 ms.");
    } else if (demo) lines.emplace_back("Demo recording. It shows how to read a trace, not a crash from this session.");
    else if (crash != findings.end()) {
        auto details = json.object(label(*crash, "details"));
        lines.emplace_back("A monitored process stopped unexpectedly (process " + label(details, "pid") +
                           ", signal " + label(details, "signal") + ").", std::string(text(refs(*crash), "0")));
    } else if (text(capture, "trigger") == "manual")
        lines.emplace_back("Someone started this capture manually. That alone does not indicate a failure.");
    else lines.emplace_back("The recording does not say why it was captured.");

    auto utc = text(summary, "trigger_utc");
    if (!demo && !utc.empty()) lines.emplace_back("Recorder trigger: " + std::string(utc) + " UTC (device clock).");
    else lines.emplace_back("No wall-clock time was recorded for this capture.");
    if (auto last = timestamp(capture, "last_sat_ns"); first && last && *last >= *first)
        lines.emplace_back("Recorded span: " + relative_time(static_cast<Wide>(*last) - *first).substr(1) +
                           ". Event times start at +0ns.");
    else lines.emplace_back("This recording has no usable timing reference.");
    if (auto gaps = number(capture, "trace_gaps"); gaps && *gaps > 0)
        lines.emplace_back("Some activity was not recorded (" + std::to_string(*gaps) + " trace gaps).");

    lines.emplace_back("#02  Why it happened");
    if (deadline_demo) lines.emplace_back("The trace measures the miss; the intentional wait is known from the test code.");
    else lines.emplace_back("Root cause not established by this recording.");
    if (crash != findings.end()) {
        lines.emplace_back("The signal tells us how the process stopped, not who or what sent it.");
        lines.emplace_back("Next step: check application and supervisor logs around the trigger.");
    } else lines.emplace_back("The timeline shows what was recorded, not proof that one event caused another.");

    lines.emplace_back("#03  Sequence of events");
    auto timeline = json.read(body, "$.timeline", true);
    for (const auto &event : timeline) {
        auto type = text(event, "type");
        std::string description;
        const auto pid = text(event, "pid");
        const auto process = pid.empty() ? std::string("A process") : "Process " + std::string(pid);
        if (type == "PROCESS_CREATE") description = process + " started.";
        if (type == "PROCESS_EXIT") description = process + " exited (reason not recorded here).";
        if (type == "TRACE_GAP") description = "Part of the activity was not recorded.";
        if (type == "TASK_RELEASE") description = "A job was released and could start running.";
        if (type == "TASK_COMPLETE") description = "A job finished.";
        if (!description.empty()) lines.emplace_back(when(event, "ts_ns") + "  " + description,
                                                     std::string(text(event, "event_id")));
    }
    if (timeline.empty()) lines.emplace_back("No process starts or exits, job markers, or gaps were selected.");

    lines.emplace_back("#04  What to investigate");
    auto counts = json.object(body, "$.finding_counts");
    for (const auto &finding : findings) {
        auto rule = text(finding, "rule");
        auto details = json.object(label(finding, "details"));
        std::string clue;
        if (rule == "deadline_violation") {
            if (text(details, "status") == "late") clue = "Observed: a job finished " + duration(details, "lateness_ns") + " after its deadline.";
            else clue = "Observed: a job passed its deadline without a recorded finish by then.";
        } else if (rule == "deadline_indeterminate") clue = "Unknown: there is not enough evidence to tell whether a job met its deadline.";
        else if (rule == "ready_delay") clue = "Clue: work waited " + duration(details, "duration_ns") + " to run. Check processor load and priorities.";
        else if (rule == "ipc_delay") clue = "Clue: a request took " + duration(details, "duration_ns") + " to get a reply. Check both programs.";
        else if (rule == "recorder_drop") clue = "Observed: the recorder reported lost data. Check capture settings.";
        if (clue.empty()) continue;
        auto time = timestamp(finding, "first_evidence_ns");
        lines.push_back((time ? when(finding, "first_evidence_ns") + " (first evidence)  " : "") + clue);
        for (const auto &ref : refs(finding)) lines.emplace_back("Source " + ref.second.text, ref.second.text);
    }
    if (findings.empty()) lines.emplace_back("No warning matched. That does not prove the system was healthy.");
    for (const auto &count : counts) {
        if (count.second.number && *count.second.number > 2 && count.first != "trace_gap") {
            lines.emplace_back("Only the first two examples per finding type are shown.");
            break;
        }
    }
    return lines;
}

class Worker {
    std::mutex mutex;
    std::condition_variable ready;
    bool closing = false;
    std::uint64_t latest = 0;
    std::optional<Job> pending;
    std::unique_ptr<const View> completed;
    std::thread thread;

    bool current(std::uint64_t generation) {
        std::lock_guard<std::mutex> lock(mutex);
        return !closing && generation == latest;
    }

    void run(const Source &source) {
        std::unique_ptr<Client> client;
        std::unique_ptr<Json> json;
        while (true) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                ready.wait(lock, [&] { return closing || pending.has_value(); });
                if (closing) return;
                job = std::move(*pending);
                pending.reset();
            }
            auto view = std::make_unique<View>();
            view->generation = job.generation;
            try {
                if (!json) json = std::make_unique<Json>();
                if (!client) client = std::make_unique<Client>(source);
                fetch(*client, *json, job, *view);
            } catch (const std::exception &e) {
                view->error = e.what();
            }
            std::lock_guard<std::mutex> lock(mutex);
            if (!closing && latest == job.generation) completed = std::move(view);
        }
    }

    void fetch(Client &client, Json &json, Job job, View &view) {
        auto &r = job.request;
        if (job.screen == Screen::overview) {
            view.summary = json.object(client.query(ipc::get_health));
            if (number(view.summary, "incidents") == 1) {
                Request one;
                one.limit = 1;
                auto rows = json.read(client.query(ipc::list_incidents, one), "$.rows", true);
                if (!rows.empty()) view.summary["only_incident"] = {label(rows.front(), "id"), {}};
            }
            return;
        }
        if (job.screen == Screen::reconstruction) {
            view.story = explain(json, client.query(ipc::get_reconstruction, r));
            return;
        }
        if (job.screen == Screen::source) {
            if (!r.record_index) view.summary = json.object(client.query(ipc::get_incident, r));
            else {
                auto rows = json.read(client.query(ipc::get_events, r), "$.rows", true);
                if (rows.size() != 1 || number(rows.front(), "record_index") != r.record_index)
                    throw std::runtime_error("Source record not available");
                view.summary = std::move(rows.front());
            }
            return;
        }
        if (!r.incident.empty() && !job.extent) {
            Request detail;
            detail.incident = r.incident;
            view.summary = json.object(client.query(ipc::get_incident, detail));
            auto first = number(view.summary, "first_ns"), last = number(view.summary, "last_ns");
            if (first && last && *first <= *last) job.extent = Range{*first, *last};
        }
        view.extent = job.extent;
        if (job.screen == Screen::incidents && !r.incident.empty()) return;
        if (job.screen != Screen::incidents && r.incident.empty()) return;

        auto opcode = job.screen == Screen::incidents ? ipc::list_incidents :
            job.screen == Screen::messages ? ipc::get_ipc : job.raw ? ipc::get_events : ipc::get_timeline;
        view.cursor = job.cursor;
        // For G, walk cursor pages off the UI thread, keeping only the last page
        // and bounded back history. New jobs cancel the walk between calls.
        while (current(job.generation)) {
            r.after_id = view.cursor.id;
            r.after_ts = view.cursor.ts;
            r.after_seq = view.cursor.seq;
            auto body = client.query(opcode, r);
            view.rows = json.read(body, "$.rows", true);
            auto next = json.object(body, "$.next");
            view.next = {std::string(text(next, "after_id")), number(next, "after_ts"), number(next, "after_seq")};
            if (view.next && view.next == view.cursor) throw std::runtime_error("service cursor did not advance");
            if (!job.tail || !view.next) return;
            remember(view.back, view.cursor);
            view.cursor = view.next;
        }
    }

public:
    explicit Worker(Source source) : thread([this, source = std::move(source)] { run(source); }) {}
    ~Worker() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            closing = true;
        }
        ready.notify_one();
        thread.join();
    }
    void post(Job job) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            latest = job.generation;
            pending = std::move(job);
            completed.reset();
        }
        ready.notify_one();
    }
    std::unique_ptr<const View> take() {
        std::lock_guard<std::mutex> lock(mutex);
        return std::move(completed);
    }
};

bool filter(std::string_view input, Request &out) {
    std::istringstream tokens{std::string(input)};
    Request parsed;
    for (std::string token; tokens >> token;) {
        auto eq = token.find('=');
        if (eq == std::string::npos || eq + 1 == token.size()) return false;
        auto key = token.substr(0, eq);
        auto value = std::string_view(token).substr(eq + 1);
        if (key == "type") { parsed.type = value; continue; }
        auto dest = key == "pid" ? &parsed.pid : key == "tid" ? &parsed.tid : key == "cpu" ? &parsed.cpu : nullptr;
        Ns n = 0;
        auto end = value.data() + value.size();
        auto result = std::from_chars(value.data(), end, n);
        if (!dest || result.ec != std::errc{} || result.ptr != end || n < 0) return false;
        *dest = n;
    }
    out = std::move(parsed);
    return true;
}

int column(Ns ts, Range range, int width) {
    auto offset = static_cast<Wide>(ts) - range.first;
    auto span = static_cast<Wide>(range.last) - range.first;
    return span == 0 ? 0 : static_cast<int>(offset * (width - 1) / span);
}

char state_mark(const Object &row) {
    auto state = text(row, "state");
    if (text(row, "type") == "THREAD_EXIT" || state == "DEAD" || state == "EXIT") return 'X';
    if (state == "RUNNING") return 'R';
    if (state == "READY") return 'Q';
    if (state == "IDLE" || state == "OTHER") return '.';
    for (auto blocked : {"BLOCKED", "STOPPED", "SEND", "RECEIVE", "REPLY", "WAITPAGE",
                         "SIGSUSPEND", "SIGWAITINFO", "NANOSLEEP", "MUTEX", "CONDVAR", "JOIN", "INTR", "SEM"})
        if (state == blocked) return 'B';
    return '?';
}

struct Cell {
    char mark = '?';
    std::string owner;
    bool uncertain = false, gap = false;
    void add(char m, const std::string &id) {
        if (m == '?') uncertain = true;
        else if (mark == '?') { mark = m; owner = id; }
        else if (mark != m || owner != id) mark = '*';
    }
    char symbol() const { return gap ? '!' : uncertain ? '?' : mark; }
};

using Lanes = std::map<std::string, std::vector<Cell>>;
void raster(const View &view, Range range, int width, bool filtered, Lanes &cpu, Lanes &thread) {
    std::vector<bool> gap(width, false), uncertain(width, false);
    for (const auto &row : view.rows) {
        auto ts = number(row, "ts_ns"), end = number(row, "end_ns");
        auto type = text(row, "type"), quality = text(row, "quality");
        bool missing = type == "TRACE_GAP" || type == "coverage" || quality == "gap" || quality == "uncalibrated";
        if (!ts) {
            // Without a timestamp, the missing records cannot be placed on the ruler.
            if (missing) std::fill(uncertain.begin(), uncertain.end(), true);
            continue;
        }
        auto finish = end && *end > *ts && (!filtered || missing) ? *end - 1 : *ts;
        if (*ts > range.last || finish < range.first) continue;
        int a = column(std::max(*ts, range.first), range, width);
        int b = column(std::min(finish, range.last), range, width);
        if (missing) {
            auto &cells = type == "TRACE_GAP" || quality == "gap" ? gap : uncertain;
            std::fill(cells.begin() + a, cells.begin() + b + 1, true);
            continue;
        }
        auto mark = state_mark(row);
        auto state = text(row, "state");
        if (state.empty() && type != "THREAD_EXIT") continue;
        auto instance = text(row, "thread_instance");
        std::string owner = label(row, "pid") + "/" + label(row, "tid");
        if (!instance.empty()) owner += "#" + std::string(instance);
        auto add = [&](Lanes &lanes, std::string name, char m, const std::string &id) {
            auto &cells = lanes.try_emplace(std::move(name), width).first->second;
            for (int c = a; c <= b; ++c) cells[c].add(m, id);
        };
        if (number(row, "cpu") && (mark == 'R' || type == "cpu"))
            add(cpu, "CPU " + label(row, "cpu"), instance.empty() ? '?' : mark, owner);
        if (number(row, "pid") && number(row, "tid") && type != "cpu")
            add(thread, owner, instance.empty() ? '?' : mark, {});
    }
    // Omitted pages can hide conflicts in a bucket (including timestamp ties).
    if (view.cursor.ts && !view.rows.empty()) {
        auto ts = number(view.rows.front(), "ts_ns");
        if (ts && *ts >= range.first)
            std::fill(uncertain.begin(), uncertain.begin() + column(std::min(*ts, range.last), range, width) + 1, true);
    }
    if (view.next.ts && *view.next.ts <= range.last)
        std::fill(uncertain.begin() + column(std::max(*view.next.ts, range.first), range, width), uncertain.end(), true);
    for (auto lanes : {&cpu, &thread})
        for (auto &lane : *lanes)
            for (int c = 0; c < width; ++c) {
                lane.second[c].gap |= gap[c];
                lane.second[c].uncertain |= uncertain[c];
            }
}

class App {
    Worker &worker;
    std::string source, incident;
    Screen screen = Screen::overview;
    Request predicates;
    std::optional<Range> extent, zoom;
    std::unique_ptr<const View> view;
    std::vector<Cursor> history;
    Job job;
    std::size_t selected = 0;
    int evidence_offset = 0, lane_offset = 0, speed = 2;
    int height = 0, width = 0;
    bool busy = false, detail = false, evidence = false, help = false, raw = false;
    bool playing = false, select_last = false, dirty = true, full_timeline = false;
    Screen browse_for = Screen::reconstruction;
    char prompt = 0;
    std::string input, filter_text, search, notice, error;
    std::optional<Ns> anchor;
    std::string anchor_id;
    std::size_t story_focus = std::string::npos;
    int story_offset = 0;
    std::optional<Ns> source_record;
    Clock::time_point next_step{}, refresh{};

    bool events() const { return screen == Screen::timeline || screen == Screen::messages; }
    bool story() const { return screen == Screen::reconstruction; }
    static bool enter_key(int ch) { return ch == '\n' || ch == '\r' || ch == KEY_ENTER; }
    const Object *row() const { return view && selected < view->rows.size() ? &view->rows[selected] : nullptr; }
    std::optional<Range> window() const { return zoom ? zoom : extent; }

    std::optional<Range> page_window() const {
        if (screen != Screen::timeline || full_timeline || zoom || !view ||
            (!view->cursor && !view->next)) return std::nullopt;
        std::optional<Range> page;
        for (const auto &event : view->rows) {
            auto ts = number(event, "ts_ns");
            if (!ts) continue;
            if (!page) page = Range{*ts, *ts};
            else page->last = *ts;
        }
        return page;
    }

    void submit(Cursor cursor = {}, bool tail = false, bool keep = false) {
        job.screen = screen;
        job.request = events() ? predicates : Request{};
        job.request.incident = events() || detail || story() || screen == Screen::source ? incident : "";
        if (screen == Screen::source) job.request.record_index = source_record;
        job.request.limit = 32;
        if (events() && zoom) { job.request.from = zoom->first; job.request.to = zoom->last; }
        job.extent = events() ? extent : std::nullopt;
        job.cursor = std::move(cursor);
        job.tail = tail;
        job.raw = raw;
        ++job.generation;
        busy = dirty = true;
        error.clear();
        if (!keep) { view.reset(); selected = 0; lane_offset = 0; }
        worker.post(job);
    }

    void reset_page() {
        history.clear();
        playing = select_last = false;
        anchor.reset();
        anchor_id.clear();
    }

    void open(Screen target) {
        browse_for = target == Screen::messages || target == Screen::timeline ? target : Screen::reconstruction;
        bool choose = (target == Screen::timeline || target == Screen::messages) && incident.empty();
        screen = choose ? Screen::incidents : target;
        reset_page();
        detail = evidence = false;
        evidence_offset = 0;
        story_focus = std::string::npos;
        story_offset = 0;
        notice = choose ? "Choose an incident to continue." : "";
        submit();
    }

    std::string event_key(const Object &event) const {
        return label(event, "event_id") + ":" + label(event, "seq") + ":" + label(event, "type");
    }

    void accept() {
        auto fresh = worker.take();
        if (!fresh || fresh->generation != job.generation) return;
        busy = false;
        dirty = true;
        refresh = Clock::now() + 5s;
        if (!fresh->error.empty()) {
            error = fresh->error;
            playing = false;
            return;
        }
        if (fresh->extent) extent = fresh->extent;
        if (job.tail) history = fresh->back;
        view = std::move(fresh);
        selected = select_last && !view->rows.empty() ? view->rows.size() - 1 : 0;
        select_last = false;
        if (screen == Screen::incidents && !detail && !incident.empty() && !view->cursor && !job.tail) {
            auto current = std::find_if(view->rows.begin(), view->rows.end(), [&](const Object &item) {
                return text(item, "id") == incident;
            });
            if (current != view->rows.end()) selected = static_cast<std::size_t>(current - view->rows.begin());
        }
        if (anchor) {
            auto match = std::find_if(view->rows.begin(), view->rows.end(), [&](const Object &e) {
                return event_key(e) == anchor_id;
            });
            if (match == view->rows.end()) {
                if (view->next.ts && *view->next.ts <= *anchor) {
                    remember(history, view->cursor);
                    submit(view->next);
                    return;
                }
                match = std::find_if(view->rows.begin(), view->rows.end(), [&](const Object &e) {
                    auto ts = number(e, "ts_ns");
                    return ts && *ts >= *anchor;
                });
            }
            if (match != view->rows.end()) selected = static_cast<std::size_t>(match - view->rows.begin());
            anchor.reset();
            anchor_id.clear();
        }
    }

    void seek(int direction, bool page = false) {
        if (!view || busy) return;
        evidence_offset = 0;
        if (direction > 0) {
            if (!page && selected + 1 < view->rows.size()) ++selected;
            else if (view->next) {
                remember(history, view->cursor);
                submit(view->next);
            } else playing = false;
        } else if (!page && selected > 0) {
            --selected;
        } else if (!history.empty()) {
            auto cursor = std::move(history.back());
            history.pop_back();
            select_last = !page;
            submit(std::move(cursor));
        }
    }

    void resize_window(bool in) {
        if (!extent || !window()) return;
        auto page = page_window();
        auto range = page ? *page : *window();
        auto span = static_cast<Wide>(range.last) - range.first;
        auto total = static_cast<Wide>(extent->last) - extent->first;
        if ((in && span == 0) || (!in && span == total)) return;
        auto ts = row() ? number(*row(), "ts_ns") : std::nullopt;
        Wide center = ts ? *ts : range.first + span / 2;
        auto new_span = in ? span / 2 : std::min(total, std::max<Wide>(1, span * 2));
        auto start = std::clamp(center - new_span / 2, static_cast<Wide>(extent->first), extent->last - new_span);
        reset_page();
        if (ts) { anchor = ts; anchor_id = event_key(*row()); }
        if (new_span == total) {
            full_timeline = screen == Screen::timeline;
            zoom.reset();
        } else zoom = Range{static_cast<Ns>(start), static_cast<Ns>(start + new_span)};
        submit();
    }

    void find(bool repeat) {
        if (!view || view->rows.empty() || search.empty()) return;
        for (std::size_t i = repeat ? 1 : 0; i < view->rows.size() + (repeat ? 1 : 0); ++i) {
            auto index = (selected + i) % view->rows.size();
            for (const auto &field : view->rows[index]) {
                if (field.second.text.find(search) != std::string::npos) {
                    selected = index;
                    evidence_offset = 0;
                    notice = "Match on this page";
                    return;
                }
            }
        }
        notice = "No match on this page";
    }

    void key(int ch) {
        dirty = true;
        if (ch == KEY_RESIZE) return;
        if (prompt) {
            if (ch == 27) { prompt = 0; notice.clear(); }
            else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
                if (prompt == '/' && !filter(input, predicates)) {
                    notice = "Use space-separated pid=N tid=N cpu=N type=NAME";
                    return;
                }
                if (prompt == '/') { filter_text = input; notice.clear(); reset_page(); submit(); }
                else { search = input; find(false); }
                prompt = 0;
            } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
                if (!input.empty()) input.pop_back();
            } else if (ch >= 32 && ch <= 126 && input.size() < 160) input += static_cast<char>(ch);
            return;
        }
        if (ch == 'q') { stopped = 1; return; }
        if (ch == '?') { help = !help; playing = false; return; }
        if (help) { if (ch == 27) help = false; return; }
        notice.clear();
        if (ch >= '1' && ch <= '4') { open(static_cast<Screen>(ch - '1')); return; }
        if (ch == 's' && !incident.empty() && !story()) { open(Screen::reconstruction); return; }
        if (ch == 'r') { submit(job.cursor, job.tail, true); return; }
        if (screen == Screen::source) {
            if (ch == 27) { screen = Screen::reconstruction; submit(); }
            if (ch == KEY_UP || ch == KEY_DOWN || ch == KEY_PPAGE || ch == KEY_NPAGE)
                evidence_offset = std::clamp(evidence_offset + (ch == KEY_UP ? -1 : ch == KEY_DOWN ? 1 :
                    ch == KEY_PPAGE ? -8 : 8), 0, source_record ? 20 : 16 * 1024);
            return;
        }
        if (ch == 27 && evidence) { evidence = false; return; }
        if (ch == 27 && (detail || events() || story())) { open(Screen::incidents); return; }
        if (ch == 27 && screen == Screen::incidents) { open(Screen::overview); return; }
        if (story() && ch == 'i') {
            screen = Screen::incidents;
            detail = true;
            evidence_offset = 0;
            submit();
            return;
        }
        if (story() && (ch == '\t' || ch == 'e')) {
            if (!view || view->story.empty()) return;
            const auto size = view->story.size();
            auto i = story_focus < size ? (story_focus + 1) % size : 0;
            for (std::size_t checked = 0; checked < size; ++checked, i = (i + 1) % size) {
                if (!view->story[i].reference.empty()) { story_focus = i; return; }
            }
            notice = "No linked evidence in this summary.";
            return;
        }
        if (story() && enter_key(ch)) {
            if (!view || story_focus >= view->story.size()) { open(Screen::timeline); return; }
            std::string_view ref = view->story[story_focus].reference;
            const auto prefix = incident + ':';
            if (ref.substr(0, prefix.size()) != prefix) { notice = "Invalid evidence reference."; return; }
            ref.remove_prefix(prefix.size());
            source_record.reset();
            if (ref.substr(0, 10) != "manifest#/") {
                Ns n = 0;
                auto end = ref.data() + ref.size();
                auto parsed = std::from_chars(ref.data(), end, n);
                if (parsed.ec != std::errc{} || parsed.ptr != end || n < 0) {
                    notice = "Invalid evidence reference.";
                    return;
                }
                source_record = n;
            }
            screen = Screen::source;
            evidence_offset = 0;
            submit();
            return;
        }
        if (story() && (ch == KEY_UP || ch == KEY_PPAGE || ch == KEY_DOWN || ch == KEY_NPAGE || ch == 'j' || ch == 'k')) {
            const int step = ch == KEY_PPAGE || ch == KEY_NPAGE ? std::max(1, height - 10) : 1;
            story_focus = std::string::npos;
            story_offset = std::max(0, story_offset + (ch == KEY_UP || ch == KEY_PPAGE || ch == 'k' ? -step : step));
            return;
        }
        if ((ch == '/' && events()) || ch == 'f') {
            prompt = static_cast<char>(ch);
            input = ch == '/' ? filter_text : search;
            playing = false;
            return;
        }
        if (ch == 'n') { find(true); return; }
        const bool enter = enter_key(ch) || ch == '\t';
        if (enter || ch == 'i') {
            if (screen == Screen::overview && enter) {
                auto only = view ? text(view->summary, "only_incident") : std::string_view{};
                if (!only.empty()) { incident = only; extent.reset(); zoom.reset(); open(Screen::reconstruction); }
                else open(Screen::incidents);
                return;
            }
            if (events()) { evidence = !evidence; playing = false; evidence_offset = 0; }
            else if (screen == Screen::incidents && !detail && row()) {
                auto id = text(*row(), "id");
                if (id.empty()) return;
                if (incident != id) { extent.reset(); zoom.reset(); }
                incident = id;
                if (enter) open(browse_for);
                else { reset_page(); detail = true; evidence_offset = 0; submit(); }
            } else if (screen == Screen::incidents && detail && enter) {
                open(browse_for);
            }
            return;
        }
        if (detail || (evidence && ch != '[' && ch != ']')) {
            int max_offset = detail ? 16 * 1024 : 30;
            if (ch == KEY_UP || ch == KEY_PPAGE) evidence_offset = std::max(0, evidence_offset - (ch == KEY_UP ? 1 : 8));
            if (ch == KEY_DOWN || ch == KEY_NPAGE) evidence_offset = std::min(max_offset, evidence_offset + (ch == KEY_DOWN ? 1 : 8));
            return;
        }
        if (ch == KEY_LEFT || ch == KEY_UP || ch == '[') { playing = false; seek(-1); }
        if (ch == KEY_RIGHT || ch == KEY_DOWN || ch == ']') { playing = false; seek(1); }
        if (ch == KEY_PPAGE || ch == KEY_NPAGE) { playing = false; seek(ch == KEY_PPAGE ? -1 : 1, true); }
        if (ch == 'g' || ch == 'G') {
            reset_page();
            if (events()) zoom.reset();
            if (screen == Screen::timeline) full_timeline = false;
            select_last = ch == 'G';
            submit({}, select_last);
        }
        if (events()) {
            if (ch == '+' || ch == '=') resize_window(true);
            if (ch == '-') resize_window(false);
            if (ch == ' ' && row() && error.empty()) { playing = !playing; next_step = Clock::now(); }
            if (ch == '<') speed = std::max(0, speed - 1);
            if (ch == '>') speed = std::min(4, speed + 1);
        }
        if (screen == Screen::timeline) {
            if (ch == 'v') { raw = !raw; reset_page(); submit(); }
            if (ch == 'w') {
                full_timeline = zoom || !full_timeline;
                if (zoom) { zoom.reset(); reset_page(); submit(); }
            }
            if (ch == '{') lane_offset = std::max(0, lane_offset - 1);
            if (ch == '}') lane_offset = std::min(64, lane_offset + 1);
        }
    }

    void line(int y, std::string_view content, Tone tone = Tone::normal, int x = 0) const {
        if (y < 0 || y >= height || x >= width - 1) return;
        auto clipped = ascii(content, static_cast<std::size_t>(width - x - 1));
        const int pair = tone == Tone::accent ? 1 : tone == Tone::good ? 2 :
            tone == Tone::warning ? 3 : tone == Tone::selection ? 4 :
            tone == Tone::run ? (block_palette ? 5 : 2) : tone == Tone::ready ? (block_palette ? 6 : 1) :
            tone == Tone::blocked ? (block_palette ? 7 : 3) : tone == Tone::exit ? (block_palette ? 8 : 3) :
            tone == Tone::panel ? (block_palette ? 9 : 1) : tone == Tone::gap ? (gap_palette ? 10 : 3) : 0;
        const auto attrs = tone == Tone::selection && !palette ? A_REVERSE :
            tone == Tone::quiet ? A_DIM : pair ? A_BOLD : A_NORMAL;
        wattrset(stdscr, attrs | (palette ? COLOR_PAIR(pair) : 0));
        mvwaddnstr(stdscr, y, x, clipped.c_str(), static_cast<int>(clipped.size()));
        wattrset(stdscr, A_NORMAL);
    }

    void bar(int y, std::string_view text, Tone tone) const {
        line(y, cell(text, width - 1), tone);
    }

    void draw_story(int y, int end) {
        std::vector<std::pair<std::string, Tone>> wrapped;
        int focused_start = -1, focused_end = -1;
        const auto columns = static_cast<std::size_t>(width - 3);
        for (std::size_t i = 0; i < view->story.size(); ++i) {
            const auto &entry = view->story[i];
            std::string rendered = entry.text;
            if (!entry.reference.empty()) rendered += " [" + entry.reference + "]";
            std::string_view paragraph = rendered;
            auto tone = Tone::normal;
            if (!paragraph.empty() && paragraph.front() == '#') {
                if (!wrapped.empty()) wrapped.emplace_back("", Tone::normal);
                paragraph.remove_prefix(1);
                tone = Tone::accent;
            }
            if (i == story_focus) { focused_start = static_cast<int>(wrapped.size()); tone = Tone::selection; }
            else if (!entry.reference.empty()) tone = Tone::accent;
            while (paragraph.size() > columns) {
                auto split = paragraph.rfind(' ', columns);
                if (split == 0 || split == std::string_view::npos) split = columns;
                wrapped.emplace_back(paragraph.substr(0, split), tone);
                paragraph.remove_prefix(split + (paragraph[split] == ' ' ? 1 : 0));
            }
            wrapped.emplace_back(paragraph, tone);
            if (i == story_focus) focused_end = static_cast<int>(wrapped.size());
        }
        const int visible = end - y;
        if (focused_start >= 0 && (focused_start < story_offset || focused_end > story_offset + visible))
            story_offset = focused_end - visible > focused_start ? focused_start :
                std::clamp(story_offset, focused_end - visible, focused_start);
        story_offset = std::clamp(story_offset, 0, std::max(0, static_cast<int>(wrapped.size()) - visible));
        for (auto i = static_cast<std::size_t>(story_offset); i < wrapped.size() && y < end; ++i) {
            if (wrapped[i].second == Tone::selection) bar(y++, " " + wrapped[i].first, Tone::selection);
            else line(y++, wrapped[i].first, wrapped[i].second, 1);
        }
    }

    void fields(const Object &obj, int y, int end, bool manifest = false) const {
        int skip = evidence_offset;
        for (const auto &entry : obj) {
            if (entry.first == "manifest" && manifest) continue;
            if (skip > 0) { --skip; continue; }
            if (y < end) line(y++, entry.first + ": " + entry.second.text);
        }
        if (!manifest || y >= end) return;
        auto data = text(obj, "manifest");
        if (skip == 0) line(y++, "Manifest:");
        else --skip;
        auto chunk = static_cast<std::size_t>(width - 1);
        auto offset = std::min(data.size(), chunk * static_cast<std::size_t>(skip));
        while (y < end && offset < data.size()) {
            line(y++, data.substr(offset, chunk));
            offset += chunk;
        }
    }

    void table(int y, int end) const {
        const bool ipc = screen == Screen::messages, incidents = screen == Screen::incidents;
        const bool wide = width >= 92, latency = width >= 78;
        const int type_width = wide ? 15 : 13, id_width = wide ? 15 : 11;
        const std::string ipc_header = cell("QUALITY", 12) + (latency ? "  " + cell("LATENCY (ns)", 12) : "") +
            (wide ? "  ENDPOINT" : "");
        if (incidents) line(y++, "  INCIDENT           SCENARIO/TRIGGER REVISION", Tone::accent);
        else line(y++, "  " + cell("SAT TIME (ns)", 19, true) + "  " + cell("EVENT", type_width) + "  " +
            cell("PID/TID", id_width) + "  " + (ipc ? ipc_header : "STATE"), Tone::accent);
        if (y >= end) return;
        auto available = static_cast<std::size_t>(end - y);
        auto start = selected >= available ? selected - available + 1 : 0;
        for (auto i = start; i < view->rows.size() && y < end; ++i) {
            const auto &e = view->rows[i];
            std::string s = i == selected ? "> " : "  ";
            if (incidents) {
                s += cell(label(e, "id"), 17) + "  " +
                    cell(text(e, "scenario").empty() ? label(e, "trigger") : label(e, "scenario"), 15) +
                    "  " + label(e, "revision");
            } else {
                s += cell(label(e, "ts_ns"), 19, true) + "  " + cell(label(e, "type"), type_width) + "  " +
                    cell(label(e, "pid") + "/" + label(e, "tid"), id_width) + "  ";
                if (ipc) {
                    s += cell(label(e, "quality"), 12);
                    if (latency) s += "  " + cell(label(e, "latency_ns"), 12);
                    if (wide) s += "  " + label(e, "endpoint");
                } else s += label(e, "state");
            }
            if (i == selected) bar(y++, s, Tone::selection);
            else line(y++, s, text(e, "type") == "TRACE_GAP" ? Tone::warning : Tone::normal);
        }
    }

    int timeline(int y, int end, bool dashboard) const {
        auto page = page_window();
        auto range = page ? page : window();
        if (!range) { line(y++, "No calibrated time extent"); return y; }
        constexpr int gutter = 23;
        const bool single_time = range->first == range->last;
        int columns = single_time ? 1 : std::min(200, width - gutter - 1);
        const auto selected_time = row() ? number(*row(), "ts_ns") : std::nullopt;
        const int cursor_col = selected_time && *selected_time >= range->first && *selected_time <= range->last ?
            column(*selected_time, *range, columns) : -1;
        Lanes cpu, threads;
        raster(*view, *range, columns, !filter_text.empty(), cpu, threads);
        if (dashboard) {
            auto banner = cell(" ACTIVITY TIMELINE  /  CPU + THREADS", width - 1);
            auto scope = page ? std::string("CURRENT PAGE") : zoom ? "ZOOMED WINDOW" : "FULL CAPTURE";
            banner.replace(banner.size() - scope.size() - 2, scope.size(), scope);
            bar(y++, banner, Tone::panel);
        }
        if (single_time)
            line(y++, "Single timestamp (ns): " + std::to_string(range->first) + " (no duration)");
        else
            line(y++, std::string(page ? "Page window (ns): " : "Window (ns): ") +
                std::to_string(range->first) + " .. " + std::to_string(range->last));
        if (!single_time && (dashboard || (height >= 24 && width >= 80))) {
            line(y, "Elapsed in view", Tone::quiet);
            const Wide span = static_cast<Wide>(range->last) - range->first;
            const int ticks = columns >= 75 ? 4 : 2;
            std::string marks(columns, '-');
            for (int i = 0; i <= ticks; ++i) {
                const auto pos = i * (columns - 1) / ticks;
                auto tick = relative_time(span * i / ticks);
                const auto shift = i == ticks ? static_cast<int>(tick.size()) - 1 : 0;
                line(y, tick, Tone::accent, gutter + pos - shift);
                marks[pos] = '+';
            }
            if (cursor_col >= 0) marks[cursor_col] = '|';
            line(++y, marks, Tone::quiet, gutter);
            if (cursor_col >= 0) line(y, "|", Tone::selection, gutter + cursor_col);
            ++y;
        }
        int skip = std::min(lane_offset, std::max(0, static_cast<int>(cpu.size() + threads.size()) - 1));
        int visible = std::max(2, dashboard ? end - y - 2 : (end - y - 3) / 2);
        for (auto lanes : {&cpu, &threads}) {
            // Keep at least one row for each lane class in the compact layout.
            int count = lanes == &cpu && !threads.empty() ? visible - 1 : visible;
            for (const auto &lane : *lanes) {
                if (skip > 0) { --skip; continue; }
                if (count-- <= 0) break;
                --visible;
                if (dashboard && lanes == &threads) line(y, "Thread " + cell(lane.first, gutter - 8), Tone::quiet);
                else line(y, cell(lane.first, gutter - 1), Tone::accent);
                std::string marks;
                for (const auto &cell : lane.second) marks += cell.symbol();
                for (std::size_t from = 0, to; from < marks.size(); from = to) {
                    to = marks.find_first_not_of(marks[from], from);
                    if (to == marks.npos) to = marks.size();
                    const char mark = marks[from];
                    auto tone = mark == '!' ? Tone::gap : mark == '?' ? Tone::quiet : mark == 'R' ? Tone::run : mark == 'Q' ? Tone::ready :
                        mark == 'B' ? Tone::blocked : mark == 'X' ? Tone::exit : mark == '*' ? Tone::warning : Tone::normal;
                    auto segment = marks.substr(from, to - from);
                    if (block_palette && (tone == Tone::run || tone == Tone::ready || tone == Tone::blocked || tone == Tone::exit))
                        std::fill(segment.begin() + 1, segment.end(), ' ');
                    line(y, segment, tone, gutter + static_cast<int>(from));
                }
                if (cursor_col >= 0)
                    line(y, std::string_view(marks).substr(cursor_col, 1), Tone::selection, gutter + cursor_col);
                ++y;
            }
        }
        if (cursor_col >= 0) {
            if (dashboard) line(y, "Selected " + relative_time(static_cast<Wide>(*selected_time) - range->first), Tone::accent);
            line(y, "^", Tone::selection, gutter + cursor_col);
        }
        ++y;
        if (dashboard) {
            int x = 0;
            for (auto chip : {std::pair{" R Running ", Tone::run}, {" Q Ready ", Tone::ready},
                 {" B Blocked ", Tone::blocked}, {" X Exit ", Tone::exit}, {" ! Trace gap ", Tone::gap},
                 {" ? Unknown ", Tone::quiet}, {" * Mixed ", Tone::warning}, {" . Other ", Tone::normal}}) {
                line(y, chip.first, chip.second, x);
                x += static_cast<int>(std::string_view(chip.first).size()) + 1;
            }
        } else line(y, "R Run Q Ready B Blocked X Exit ! Gap ? Unknown * Mixed . Other");
        ++y;
        return y;
    }

    void timeline_panels(int y, int end) const {
        if (end - y < 3) return;
        const int split = width * 3 / 5, right = split + 2;
        const int right_width = width - right - 1;
        const auto page = page_window();
        const auto range = page ? page : window();
        auto left = [&](int row, std::string_view value, Tone tone) {
            line(row, cell(value, split), tone);
        };
        auto inspector = [&](int row, std::string_view value, Tone tone = Tone::normal) {
            if (row < end) line(row, cell(value, right_width), tone, right);
        };
        for (int i = y; i < end; ++i) line(i, "|", Tone::quiet, split);
        left(y, " EVENT STREAM", Tone::panel);
        inspector(y++, " EVENT INSPECTOR", Tone::panel);
        left(y++, "  " + cell("OFFSET", 14) + cell("EVENT", 20) + cell("PID/TID", 15) + "STATE", Tone::accent);
        const int top = y;
        const auto available = static_cast<std::size_t>(end - y);
        auto start = selected >= available ? selected - available + 1 : 0;
        for (auto i = start; i < view->rows.size() && y < end; ++i) {
            const auto &event = view->rows[i];
            auto ts = number(event, "ts_ns");
            left(y++, std::string(i == selected ? "> " : "  ") +
                cell(ts && range ? relative_time(static_cast<Wide>(*ts) - range->first) : "-", 14) +
                cell(label(event, "type"), 20) + cell(label(event, "pid") + "/" + label(event, "tid"), 15) +
                label(event, "state"), i == selected ? Tone::selection :
                text(event, "type") == "TRACE_GAP" ? Tone::warning : Tone::normal);
        }
        if (const auto *event = row()) {
            auto quality = label(*event, "quality");
            inspector(top - 1, " " + label(*event, "type") + "  #" + label(*event, "seq"),
                text(*event, "type") == "TRACE_GAP" ? Tone::warning : Tone::accent);
            inspector(top, " CPU " + label(*event, "cpu") + "  |  PID/TID " + label(*event, "pid") + "/" + label(*event, "tid"));
            inspector(top + 1, " State: " + label(*event, "state") + "  |  " + quality,
                quality == "gap" || quality == "uncalibrated" || quality == "UNKNOWN" ? Tone::warning : Tone::normal);
            auto ts = number(*event, "ts_ns");
            inspector(top + 2, ts && range ? " In view: " + relative_time(static_cast<Wide>(*ts) - range->first) :
                " In view: unknown", Tone::accent);
            inspector(top + 3, " SAT time: " + label(*event, "ts_ns") + " ns");
            inspector(top + 4, " Source SHA-256: " + label(*event, "sha256").substr(0, 16), Tone::quiet);
            inspector(top + 5, " Enter for full evidence", Tone::quiet);
        }
    }

    int draw() {
        werase(stdscr);
        getmaxyx(stdscr, height, width);
        if (height < 20 || width < 64) {
            line(0, "Resize terminal to at least 64x20 (q quits)");
        } else {
            bar(0, "IRIS | " + source + (incident.empty() ? "" : " | " + incident), Tone::selection);
            constexpr std::string_view tabs[]{" 1 Overview ", " 2 Incidents ", " 3 Timeline ", " 4 IPC "};
            int x = 0;
            for (int i = 0; i < 4; ++i) {
                line(1, tabs[i], static_cast<int>(screen) == i && !help ? Tone::selection : Tone::accent, x);
                x += static_cast<int>(tabs[i].size()) + 2;
            }
            line(2, std::string(width - 1, '-'), Tone::quiet);
            if (help) {
                line(3, "Navigation", Tone::accent);
                line(5, "2: incidents   Enter: read what happened   i: technical details");
                line(6, "3/4: Enter opens event evidence   Esc: back");
                line(7, "Arrows or [ ]: seek    PgUp/PgDn: pages    g/G: first/last");
                line(8, "+/-: zoom    { }: scroll lanes    v: raw/derived timeline");
                line(9, "Space: event playback    </>: speed    r: refresh/retry");
                line(10, "/: filter (pid=N tid=N cpu=N type=NAME); empty clears");
                line(11, "f: find on this page (case-sensitive)    n: next match");
                line(13, "CPU lanes show occupancy. Thread lanes show state.");
                line(14, "! means trace gap; ? means unknown or incomplete; * means mixed.");
                line(15, "w: switch between page and full timeline window");
            } else {
                const char *name = screen == Screen::source ? (source_record ? "Source event" : "Source manifest") :
                    story() ? "Incident reconstruction" : screen == Screen::overview ? "Start here" : screen == Screen::incidents ?
                    (detail ? "Incident evidence" : "Incidents") : screen == Screen::messages ? "IPC" :
                    (raw ? "Timeline / raw events" : "Timeline / scheduling");
                static constexpr int rates[]{1, 2, 4, 8, 10};
                std::string title = name;
                if (events()) title += std::string(playing ? " | Playing " : " | Paused ") +
                    std::to_string(rates[speed]) + " events/s";
                if (evidence && row()) title = "Event evidence | " + label(*row(), "type") + " | #" + label(*row(), "seq");
                line(3, title, Tone::accent);
                int end = height - 4;
                if (view) {
                    if (screen == Screen::overview) {
                        auto state = label(view->summary, "state");
                        auto count = number(view->summary, "incidents");
                        line(5, "Find out what happened in a recording.", Tone::accent);
                        line(6, "State: " + state, state == "ready" || state == "offline" ? Tone::good : Tone::warning);
                        line(6, "Incidents: " + label(view->summary, "incidents"), Tone::accent, 28);
                        bool only = !text(view->summary, "only_incident").empty();
                        line(9, only ? "[Enter] Read what happened" : "[Enter] Browse incidents", Tone::selection);
                        if (count && *count == 0)
                            line(11, "No captures yet. The list updates after a capture is imported.");
                        else {
                            line(11, "See what happened, when it happened, and what is known.");
                            line(12, "The technical timeline and evidence are still available.", Tone::quiet);
                        }
                    } else if (story()) draw_story(5, end + 1);
                    else if (screen == Screen::source) {
                        line(5, source_record ? "Exact record linked from the summary" : "Original capture metadata", Tone::quiet);
                        fields(view->summary, 7, end, !source_record);
                    }
                    else if (detail) fields(view->summary, 5, end, true);
                    else if (evidence && row()) fields(*row(), 5, end);
                    else if (view->rows.empty()) {
                        line(5, screen == Screen::incidents ? "No imported incidents yet." : "No matching rows.");
                        line(7, screen == Screen::incidents ? "Capture an incident, then press r to refresh." :
                            "Try clearing the filter with /, then Enter.", Tone::quiet);
                    }
                    else {
                        int y = 5;
                        const bool dashboard = screen == Screen::timeline && width >= 120 && height >= 30;
                        if (screen == Screen::timeline) y = timeline(y, dashboard ? end - 8 : end, dashboard);
                        if (dashboard) timeline_panels(y + 1, end);
                        else table(y, end);
                    }
                }
                if (events() && !filter_text.empty()) line(height - 4, "Filter: " + filter_text);
            }
            if (!error.empty()) line(height - 3, std::string(view ? "Stale: " : "Unavailable: ") + error + " (r retries)", Tone::warning);
            else if (busy) line(height - 3, job.tail ? "Seeking last row..." : "Loading...");
            else if (!notice.empty()) line(height - 3, notice);
            else if (view && row()) line(height - 3, "Row " + std::to_string(selected + 1) + "/" +
                std::to_string(view->rows.size()) + (view->next ? " | More pages" : " | Last page"));
            if (prompt) {
                auto visible = static_cast<std::size_t>(width - 13);
                line(height - 2, std::string(prompt == '/' ? "Filter: " : "Find: ") +
                    input.substr(input.size() > visible ? input.size() - visible : 0) + "_", Tone::selection);
                line(height - 1, " Enter apply  Esc cancel", Tone::quiet);
            } else {
                std::string_view keys = help ? "? or Esc close help" : screen == Screen::source ?
                    "Esc summary  Up/Down scroll  3 timeline" : story() ?
                    (story_focus == std::string::npos ? "Tab pick evidence  Enter timeline  Up/Down scroll" :
                    "Enter open evidence  Tab next evidence  Up/Down scroll") : screen == Screen::overview ?
                    "Enter start  2 all incidents  r refresh" : detail ? "Enter inspect  Arrows scroll  Esc back" : evidence ?
                    "Enter close  Arrows scroll  Esc back" : screen == Screen::incidents ?
                    (browse_for == Screen::reconstruction ? "Enter read summary  i details  Arrows select  f find" :
                     "Enter inspect  i details  Arrows select  f find") : screen == Screen::timeline ?
                    "Enter evidence  +/- zoom  Space play  / filter  Esc back" :
                    "Enter evidence  Arrows select  / filter  Esc back";
                bar(height - 2, std::string(" ") + std::string(keys), Tone::selection);
                line(height - 1, screen == Screen::timeline && !help && !evidence ?
                    " PgUp/PgDn pages   w page/full   ? help   q quit" : " ? help   q quit", Tone::quiet);
            }
        }
        wnoutrefresh(stdscr);
        return doupdate();
    }

public:
    App(Worker &w, std::string mode) : worker(w), source(std::move(mode)) {}
    void run(Profile *profile) {
        submit();
        auto next_draw = Clock::now();
        auto last_draw = next_draw - 100ms;
        while (!stopped) {
            accept();
            auto now = Clock::now();
            if (playing && !busy && now >= next_step) {
                static constexpr int delay[]{1000, 500, 250, 125, 100};
                seek(1);
                next_step = now + std::chrono::milliseconds(delay[speed]);
                dirty = true;
            }
            if (!busy && screen == Screen::overview && now >= refresh) submit({}, false, true);
            if (dirty && now >= next_draw) {
                const bool measure = profile && screen == Screen::timeline && view && !busy && !help && !evidence;
                const auto started = measure ? Clock::now() : Clock::time_point{};
                if (draw() != ERR && measure && width >= 120 && height >= 30)
                    profile->rendered(started, !playing && !prompt);
                dirty = false;
                last_draw = now;
                next_draw = now + 100ms;
            }
            auto wait = playing || busy || dirty ? 25ms : 100ms;
            if (dirty) wait = std::clamp(std::chrono::ceil<std::chrono::milliseconds>(next_draw - Clock::now()), 0ms, wait);
            wtimeout(stdscr, static_cast<int>(wait.count()));
            int ch = wgetch(stdscr);
            if (ch != ERR && !stopped) {
                if (profile) profile->input();
                key(ch);
                // Keep the background cap, but let keyboard-driven changes paint at up to 20 Hz.
                next_draw = std::min(next_draw, last_draw + 50ms);
            }
        }
    }
};

constexpr const char *usage = "Usage: iris [--db FILE | --offline BUNDLE | --help]\n";
} // namespace

int main(int argc, char **argv) {
    Source source;
    std::string mode = "Native";
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    if (argc != 1) {
        if (argc != 3 || !*argv[2]) { std::cerr << usage; return 2; }
        std::string_view option(argv[1]);
        if (option == "--db") { source.database = argv[2]; mode = "Database"; }
        else if (option == "--offline") { source.bundle = argv[2]; mode = "Offline bundle"; }
        else { std::cerr << usage; return 2; }
    }
    const char *term = std::getenv("TERM");
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || !term || !*term) {
        std::cerr << "iris: an interactive terminal with TERM set is required\n";
        return 2;
    }
    std::optional<Profile> profile;
    if (std::getenv("IRIS_TUI_PROFILE")) profile.emplace();
    try {
        Worker worker(std::move(source));
        Terminal terminal;
        std::signal(SIGINT, stop);
        std::signal(SIGTERM, stop);
        std::signal(SIGHUP, stop);
        App(worker, std::move(mode)).run(profile ? &*profile : nullptr);
    } catch (const std::exception &e) {
        std::cerr << "iris: " << ascii(e.what(), 240) << '\n';
        return 1;
    }
    if (profile) profile->report();
    return 0;
}
