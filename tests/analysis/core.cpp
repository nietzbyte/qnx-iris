#include "../../src/core/database.hpp"
#include "../../src/daemon/protocol.hpp"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

using namespace iris::analysis;
namespace {
void expect(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}
template <class F> void rejects(F action) {
    try {
        action();
    } catch (const std::exception &) {
        return;
    }
    throw std::runtime_error("invalid input accepted");
}
void codec() {
    using namespace iris::ipc;
    auto wire = encode({1, 0x01020304, "{}"});
    const unsigned char golden[] = {'I', 'R', 0, 1, 0, 1, 0, 0, 1, 2, 3, 4, 0, 0, 0, 2, '{', '}'};
    expect(wire == std::string(reinterpret_cast<const char *>(golden), sizeof(golden)),
           "wire compatibility");
    expect(health_request(wire, true, "result").payload == "result", "health dispatch");
    auto error = [&](const std::string &message, bool role, int code) {
        try {
            health_request(message, role, "");
        } catch (const Error &e) {
            expect(e.code == code, "wrong protocol error");
            return;
        }
        throw std::runtime_error("invalid request accepted");
    };
    error(wire, false, EACCES);
    error(wire.substr(0, 10), true, EINVAL);
    error(wire + "x", true, EMSGSIZE);
    auto future = wire;
    future[3] = 2;
    error(future, true, ENOTSUP);
    error(encode({12, 1, "{}"}), true, ENOTSUP);
    error(encode({1, 1, "{}x"}), true, EINVAL);
    rejects([] { encode({1, 1, std::string(65537, 'x')}); });
    expect(decode(encode({1, 9, std::string(65536, 'x')})).payload.size() == 65536, "maximum frame");
}

Event record(Number index, Number ns, std::string type, std::string state = {}) {
    Event e;
    e.index = index;
    e.ns = ns;
    e.type = std::move(type);
    e.state = std::move(state);
    e.pid = 42;
    e.tid = 2;
    return e;
}
Events fixture(const fs::path &path) {
    std::ifstream in(path);
    std::string data;
    in >> data;
    expect(data == "abc", "decoder did not receive verified bytes");
    Events events{record(0, 20, "THREAD_STATE", "READY"),   record(1, 10, "THREAD_CREATE"),
                  record(2, 21, "THREAD_STATE", "RUNNING"), record(3, 22, "TRACE_GAP"),
                  record(4, 23, "THREAD_STATE", "READY"),   record(5, 24, "THREAD_EXIT"),
                  record(6, 25, "THREAD_CREATE"),           record(7, 26, "PROCESS_EXIT"),
                  record(8, 27, "PROCESS_CREATE"),          record(9, 28, "THREAD_CREATE")};
    events[7].tid.reset();
    events[8].tid.reset();
    for (const char *kind :
         {"IPC_SEND", "IPC_RECEIVE", "IPC_REPLY", "IPC_PULSE", "IPC_SEND", "IPC_SEND", "IPC_REPLY"}) {
        auto e = record(events.size(), 30 + events.size(), kind);
        e.correlation = events.size() < 13 ? "job-1" : "job-2";
        events.push_back(e);
    }
    return events;
}
Events duplicate(const fs::path &p) {
    auto e = fixture(p);
    e.push_back(e.front());
    return e;
}

// Native COMM semantics from the QNX 8.0 SAT event table: SMSG/RMSG carry
// rcvid,pid; REPLY/ERROR carry tid,pid; pulses carry scoid,pid. The pid word
// is the peer, never the owner. Receive-side events are emitted while the
// kernel unblocks the peer, so reconstruction must not attribute them to the
// running thread.
Event comm(Number index, Number ns, std::string type, std::string state,
          Number key, Number peer, std::string scope) {
    auto e = record(index, ns, std::move(type), std::move(state));
    e.pid.reset();
    e.tid.reset();
    e.native_key = key;
    e.peer = peer;
    e.native_scope = std::move(scope);
    return e;
}
Event marker(Number index, Number ns, std::string type) {
    auto e = comm(index, ns, std::move(type), {}, 0, 0, {});
    e.native_key.reset();
    e.peer.reset();
    e.correlation = "marker-1";
    return e;
}
Events comm_fixture(const fs::path &) {
    Events events;
    auto add = [&](Event e) { events.push_back(std::move(e)); };
    add(record(0, 10, "THREAD_STATE", "RUNNING"));                    // (100,1) runs on cpu 0
    add(comm(1, 11, "IPC_SEND", {}, 500, 200, "rcvid"));
    add(comm(2, 12, "IPC_RECEIVE", {}, 500, 100, "rcvid"));
    add(comm(3, 13, "IPC_REPLY", {}, 1, 100, "tid"));
    add(comm(4, 14, "IPC_PULSE", "SEND", 9, 300, "scoid"));
    add(comm(5, 15, "IPC_PULSE", "RECEIVE", 9, 100, "scoid"));
    add(marker(6, 16, "IPC_SEND"));
    add(marker(7, 17, "IPC_RECEIVE"));
    add(marker(8, 18, "IPC_REPLY"));
    auto create = record(9, 19, "PROCESS_CREATE");
    create.pid = 200;
    create.tid.reset();
    add(std::move(create));
    auto name = record(10, 20, "THREAD_NAME");
    name.pid = 200;
    name.tid = 5;
    add(std::move(name));
    auto running = record(11, 21, "THREAD_STATE", "RUNNING");
    running.pid = 200;
    running.tid = 5;
    add(std::move(running));                                          // (200,5) takes cpu 0
    add(comm(12, 22, "IPC_SEND", {}, 501, 100, "rcvid"));
    add(comm(13, 23, "IPC_RECEIVE", {}, 501, 100, "rcvid"));
    add(comm(14, 24, "IPC_ERROR", {}, 5, 200, "tid"));
    auto user = record(15, 25, "USER_MARKER");
    user.pid.reset();
    user.tid.reset();
    add(std::move(user));
    // record() presets pid=42/tid=2; comm/marker cleared them, lifecycle rows
    // below override with their own identities.
    events[0].pid = 100; events[0].tid = 1;
    events[9].pid = 200; events[9].tid.reset();
    events[10].pid = 200; events[10].tid = 5;
    events[11].pid = 200; events[11].tid = 5;
    events[15].pid.reset(); events[15].tid.reset();
    return events;
}
Events crash(const fs::path &) {
    kill(getpid(), SIGKILL);
    _exit(42);
}

void storage(const fs::path &root) {
    auto dir = root / "incident-abc123";
    fs::create_directory(dir);
    auto trace = dir / "trace.kev";
    std::ofstream(trace) << "abc";
    std::string manifest =
        R"({"schema_version":1,"incident_id":"incident-abc123","trace":"trace.kev","bytes":3,"sha256":"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad","capture_mode":"ring","clock_domain":"target-monotonic","armed_ns":"1","trigger_ns":"2","stop_requested_ns":"3","previous_stop_requested_ns":null,"actual_pretrigger_ns":null,"pre_trigger_seconds_target":30,"drop_markers":0,"missed_triggers_total":0,"manual_signals":1,"child_exit":null})";
    auto meta = dir / "manifest.json";
    std::ofstream(meta) << manifest;
    auto db = root / "db";
    {
        Store store(db);
        rejects([&] { store.import(dir, duplicate); });
        expect(store.health().find("\"incidents\":0") != std::string::npos,
               "partial incident persisted");
    }
    auto child = fork();
    if (child == -1) throw std::runtime_error("fork failed");
    if (!child) {
        Store interrupted(db);
        interrupted.import(dir, crash);
        _exit(42);
    }
    int status = 0;
    expect(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL,
           "writer interruption");
    {
        Store store(db);
        expect(store.import(dir, fixture), "first import after restart");
        std::ostringstream out;
        store.write_events("incident-abc123", out);
        expect(out.str().find("\"ts_ns\":\"20\"") != std::string::npos, "integer precision on wire");
        expect(out.str().find("\"record_index\":0") != std::string::npos, "missing provenance");
    }
    Store reopened(db);
    expect(!reopened.import(dir, fixture), "duplicate import after restart");
    std::ofstream(meta) << manifest << "\n";
    rejects([&] { reopened.import(dir, fixture); });
    std::ofstream(meta) << manifest;
    std::ofstream(trace) << "xyz";
    rejects([&] { reopened.import(dir, fixture); });
    fs::rename(trace, root / "other");
    fs::create_symlink(root / "other", trace);
    rejects([&] { reopened.import(dir, fixture); });
    Database inspect(db, SQLITE_OPEN_READONLY);
    auto n = [&](const char *sql) {
        Statement q(inspect, sql);
        q.row();
        return q.number(0);
    };
    expect(n("SELECT count(*) FROM events") == 17, "unexpected stored records");
    expect(n("SELECT count(*) FROM evidence WHERE value='matched'") == 2, "explicit IPC correlation");
    expect(n("SELECT count(*) FROM evidence WHERE value='ambiguous'") == 3, "duplicate correlation");
    expect(n("SELECT count(*) FROM evidence WHERE value='pulse'") == 1, "one-way pulse");
    expect(n("SELECT count(*) FROM evidence WHERE source=2 AND value='UNKNOWN' AND endpoint IS NULL") >=
               1,
           "running across gap");
    expect(n("SELECT count(*) FROM events WHERE record_index IN (0,2) AND thread_instance=1") == 2,
           "late create");
    expect(n("SELECT count(DISTINCT thread_instance) FROM events WHERE record_index IN (0,4,6,9)") == 4,
           "TID reuse across gap and lifecycles");
    expect(n("SELECT count(DISTINCT process_instance) FROM events WHERE record_index IN (6,9)") == 2,
           "PID reuse");

    // Native COMM fixture: peer pid must not become the owner, receive-side
    // events stay unattributed, and scoped keys must not correlate.
    auto dir2 = root / "incident-def456";
    fs::create_directory(dir2);
    std::ofstream(dir2 / "trace.kev") << "abc";
    std::string manifest2 =
        R"({"schema_version":1,"incident_id":"incident-def456","trace":"trace.kev","bytes":3,"sha256":"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad","capture_mode":"ring","clock_domain":"target-monotonic","armed_ns":"1","trigger_ns":"2","stop_requested_ns":"3","previous_stop_requested_ns":null,"actual_pretrigger_ns":null,"pre_trigger_seconds_target":30,"drop_markers":0,"missed_triggers_total":0,"manual_signals":1,"child_exit":null})";
    std::ofstream(dir2 / "manifest.json") << manifest2;
    expect(reopened.import(dir2, comm_fixture), "native COMM import");
    Database comm_db(db, SQLITE_OPEN_READONLY);
    auto cn = [&](const char *sql) {
        Statement q(comm_db, sql);
        q.row();
        return q.number(0);
    };
    auto ct = [&](const char *sql) {
        Statement q(comm_db, sql);
        q.row();
        return q.text(0);
    };
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456'") == 16,
           "COMM fixture record count");
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456' AND peer_pid IS NOT NULL") == 8,
           "peer pid stored separately");
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456' AND native_scope!=''") == 8,
           "native key scope stored");
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456' AND type LIKE 'IPC_%' AND pid IS NOT NULL") == 7,
           "send/reply/marker owner attribution");
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456' AND type LIKE 'IPC_%' AND pid IS NULL") == 4,
           "receive-side COMM stays unattributed");
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456' AND record_index IN (2,5,13,14) AND pid IS NULL AND process_instance IS NULL") == 4,
           "unattributed COMM has no invented instance");
    expect(cn("SELECT peer_pid FROM events WHERE incident='incident-def456' AND record_index=1") == 200,
           "SND peer pid is not owner");
    expect(cn("SELECT pid FROM events WHERE incident='incident-def456' AND record_index=1") == 100,
           "SND owner from running thread");
    expect(cn("SELECT tid FROM events WHERE incident='incident-def456' AND record_index=1") == 1,
           "SND owner tid from running thread");
    expect(cn("SELECT pid FROM events WHERE incident='incident-def456' AND record_index=12") == 200,
           "owner follows running thread switch");
    expect(cn("SELECT tid FROM events WHERE incident='incident-def456' AND record_index=12") == 5,
           "owner tid follows running thread switch");
    expect(ct("SELECT native_scope FROM events WHERE incident='incident-def456' AND record_index=3") == "tid",
           "reply scope is tid");
    expect(ct("SELECT native_scope FROM events WHERE incident='incident-def456' AND record_index=4") == "scoid",
           "pulse scope is scoid");
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456' AND record_index IN (1,2,12,13) AND native_scope='rcvid'") == 4,
           "rcvid scope on messages");
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456' AND record_index IN (3,14) AND native_scope='tid'") == 2,
           "tid scope on reply/error");
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456' AND record_index IN (4,5) AND native_scope='scoid'") == 2,
           "scoid scope on pulses");
    expect(cn("SELECT count(*) FROM events WHERE incident='incident-def456' AND type='THREAD_NAME' AND pid=200 AND tid=5") == 1,
           "PROCTHREAD_NAME identity");
    expect(cn("SELECT count(DISTINCT thread_instance) FROM events WHERE incident='incident-def456' AND record_index IN (10,11)") == 1,
           "thread name shares thread instance");
    expect(cn("SELECT count(*) FROM evidence e JOIN events v ON v.incident=e.incident AND v.record_index=e.source WHERE v.incident='incident-def456' AND e.value='matched'") == 2,
           "marker correlation still matched");
    expect(cn("SELECT count(*) FROM evidence e JOIN events v ON v.incident=e.incident AND v.record_index=e.source WHERE v.incident='incident-def456' AND e.value='incomplete'") == 6,
           "native COMM stays incomplete");
    expect(cn("SELECT count(*) FROM evidence e JOIN events v ON v.incident=e.incident AND v.record_index=e.source WHERE v.incident='incident-def456' AND e.value='pulse'") == 2,
           "pulse findings per pulse event");

    // Schema v1 -> v2 migration: a populated v1 database must keep every row,
    // gain nullable peer_pid/native_scope columns, and accept new writes.
    auto legacy_path = root / "legacy.db";
    {
        Database legacy(legacy_path);
        legacy.exec(R"sql(
         CREATE TABLE incidents(id TEXT PRIMARY KEY, sha256 TEXT NOT NULL, manifest TEXT NOT NULL,
           artifact_path TEXT NOT NULL, parser_version INTEGER NOT NULL, revision INTEGER NOT NULL);
         CREATE TABLE events(incident TEXT NOT NULL REFERENCES incidents(id), record_index INTEGER NOT NULL,
           ts_ns INTEGER, cpu INTEGER NOT NULL, type TEXT NOT NULL, state TEXT, pid INTEGER, tid INTEGER,
           process_instance INTEGER, thread_instance INTEGER, native_key INTEGER, correlation TEXT,
           native_header INTEGER NOT NULL, low_cycles INTEGER NOT NULL,
           PRIMARY KEY(incident,record_index));
         CREATE INDEX events_by_time ON events(incident,ts_ns,record_index);
         CREATE TABLE evidence(incident TEXT NOT NULL, source INTEGER NOT NULL, endpoint INTEGER, kind TEXT NOT NULL,
           value TEXT NOT NULL, algorithm_version INTEGER NOT NULL,
           FOREIGN KEY(incident,source) REFERENCES events(incident,record_index),
           FOREIGN KEY(incident,endpoint) REFERENCES events(incident,record_index));
         PRAGMA user_version=1;)sql");
        Statement ins(legacy, "INSERT INTO incidents VALUES(?,?,?,?,?,?)");
        ins.bind(1, "incident-old01"); ins.bind(2, "ab"); ins.bind(3, "{}");
        ins.bind(4, "/old/trace.kev"); ins.bind(5, Maybe(Number(1))); ins.bind(6, Maybe(Number(1)));
        ins.insert();
        Statement ev(legacy, "INSERT INTO events VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
        for (int i = 0; i < 3; ++i) {
            ev.bind(1, "incident-old01"); ev.bind(2, Maybe(Number(i))); ev.bind(3, Maybe(Number(100 + i)));
            ev.bind(4, Maybe(Number(0))); ev.bind(5, "IPC_SEND"); ev.bind(6, Maybe{});
            ev.bind(7, Maybe(Number(42))); ev.bind(8, Maybe(Number(2))); ev.bind(9, Maybe(Number(1)));
            ev.bind(10, Maybe(Number(1))); ev.bind(11, Maybe{}); ev.bind(12, Maybe{});
            ev.bind(13, Maybe(Number(77))); ev.bind(14, Maybe(Number(i + 1)));
            ev.insert();
        }
        Statement ed(legacy, "INSERT INTO evidence VALUES(?,?,?,?,?,1)");
        ed.bind(1, "incident-old01"); ed.bind(2, Maybe(Number(0))); ed.bind(3, Maybe{});
        ed.bind(4, "ipc"); ed.bind(5, "incomplete"); ed.insert();
    }
    {
        Store migrated(legacy_path);
        expect(migrated.import(dir2, comm_fixture), "import after v1 migration");
    }
    Database check(legacy_path, SQLITE_OPEN_READONLY);
    auto mn = [&](const char *sql) {
        Statement q(check, sql);
        q.row();
        return q.number(0);
    };
    expect(mn("PRAGMA user_version") == 2, "migration did not set user_version=2");
    expect(mn("SELECT count(*) FROM events WHERE incident='incident-old01'") == 3,
           "migration lost pre-existing rows");
    expect(mn("SELECT count(*) FROM events WHERE incident='incident-old01' AND pid=42 AND tid=2") == 3,
           "migration corrupted existing columns");
    expect(mn("SELECT count(*) FROM events WHERE incident='incident-old01' AND peer_pid IS NULL AND native_scope IS NULL") == 3,
           "migrated rows must keep NULL peer/scope");
    expect(mn("SELECT count(*) FROM evidence WHERE incident='incident-old01'") == 1,
           "migration lost evidence rows");
    expect(mn("SELECT count(*) FROM events WHERE incident='incident-def456' AND peer_pid IS NOT NULL") == 8,
           "writes after migration populate peer_pid");
    expect(mn("SELECT count(*) FROM pragma_table_info('events') WHERE name IN('peer_pid','native_scope')") == 2,
           "migration added COMM columns");
}
} // namespace
int main(int argc, char **argv) try {
    if (argc == 2) {
        auto events = decode_native(argv[1]);
        unsigned buffers = 0, threads = 0, ipc = 0, scoped = 0, peers = 0, named = 0;
        std::map<std::string, unsigned> kinds;
        for (const auto &e : events) {
            if (e.type == "BUFFER") ++buffers;
            if (e.type == "THREAD_STATE") {
                expect(e.ns.has_value(), "missing native thread timestamp");
                ++threads;
            }
            if (e.type.rfind("IPC_", 0) == 0) ++ipc;
            if (!e.native_scope.empty()) ++scoped;
            if (e.peer) ++peers;
            if (e.type == "THREAD_NAME") ++named;
            ++kinds[e.type];
            // COMM events must expose a scoped key and peer pid, never an
            // owner pid or a correlation id. USER markers are the inverse.
            if (!e.native_scope.empty()) {
                expect(e.type.rfind("IPC_", 0) == 0, "native scope on non-IPC event");
                expect(e.peer.has_value(), "scoped COMM event missing peer pid");
                expect(e.correlation.empty(), "native key used as correlation");
                expect(!e.pid && !e.tid, "COMM peer pid stored as owner");
            }
            if (!e.correlation.empty())
                expect(e.native_scope.empty(), "correlated event carries native scope");
        }
        expect(buffers > 0 && threads > 0, "native trace produced no usable events");
        std::cout << "platform-smoke records=" << events.size() << " buffers=" << buffers
                  << " calibrated_thread_events=" << threads << " ipc_events=" << ipc
                  << " scoped_keys=" << scoped << " peer_pids=" << peers
                  << " thread_names=" << named;
        for (const char *wanted : {"IPC_SEND", "IPC_RECEIVE", "IPC_REPLY", "IPC_ERROR",
                                   "IPC_PULSE", "PROCESS_CREATE", "PROCESS_EXIT",
                                   "THREAD_NAME", "THREAD_CREATE"})
            std::cout << ' ' << wanted << '=' << kinds[wanted];
        std::cout << '\n';
    }
    auto root = std::getenv("TMPDIR");
    std::string path = (fs::path(root ? root : "/tmp") / "iris-core-test-XXXXXX").string();
    expect(mkdtemp(path.data()) != nullptr, "test directory");
    struct Cleanup {
        fs::path p;
        ~Cleanup() { fs::remove_all(p); }
    } cleanup{path};
    codec();
    expect(nanoseconds(999000000, 999000000) == 1000000000, "SAT calibration");
    rejects([] { nanoseconds(1, 0); });
    rejects([] { nanoseconds(UINT64_MAX, 1); });
    storage(path);
    std::cout << "analysis core, storage recovery and protocol passed\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
