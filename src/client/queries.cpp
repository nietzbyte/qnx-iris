#include "client.hpp"
#include "report.hpp"
#include "../core/database.hpp"
#include <cerrno>
#include <chrono>
#include <set>

namespace iris::client {
using namespace analysis;
namespace {
using Clock = std::chrono::steady_clock;
[[noreturn]] void invalid() { throw ipc::Error(EINVAL, "invalid query parameters"); }

Request parse(Database &db, uint16_t opcode, std::string_view json) {
    if (json.size() > 1024) invalid();
    Statement valid(db, "SELECT CASE WHEN json_valid(?1) THEN json_type(?1) END");
    valid.bind(1, json);
    if (!valid.row() || valid.text(0) != "object") invalid();
    Request request;
    std::set<std::string> seen;
    Statement fields(db, "SELECT key,type,atom,typeof(atom) FROM json_each(?)");
    fields.bind(1, json);
    while (fields.row()) {
        auto key = fields.text(0), kind = fields.text(1);
        if (!seen.insert(key).second) invalid();
        const bool rows = opcode == ipc::get_events || opcode == ipc::get_timeline || opcode == ipc::get_ipc;
        if (key == "limit") {
            auto n = fields.number(2);
            if (kind != "integer" || n < 1 || n > 64) invalid();
            request.limit = static_cast<int>(n);
            continue;
        }
        auto *text = key == "incident" && (rows || opcode == ipc::get_incident || opcode == ipc::get_reconstruction) ? &request.incident :
                     key == "after_id" && opcode == ipc::list_incidents ? &request.after_id :
                     key == "type" && rows ? &request.type : nullptr;
        if (text) {
            *text = fields.text(2);
            if (kind != "text" || text->empty() || text->size() > 64 || text->find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != text->npos) invalid();
            continue;
        }
        if (key == "record_index" && opcode == ipc::get_events) {
            if (kind != "integer" || fields.text(3) != "integer" || fields.number(2) < 0) invalid();
            request.record_index = fields.number(2);
            continue;
        }
        auto *n = key == "from" ? &request.from : key == "to" ? &request.to :
                  key == "after_ts" ? &request.after_ts : key == "after_seq" ? &request.after_seq :
                  key == "pid" ? &request.pid : key == "tid" ? &request.tid : key == "cpu" ? &request.cpu : nullptr;
        if (!rows || !n || kind != "integer" || fields.text(3) != "integer") invalid();
        *n = fields.number(2);
        if (**n < (key == "after_ts" ? -1 : 0)) invalid();
    }
    if ((opcode != ipc::list_incidents && request.incident.empty()) ||
        bool(request.after_ts) != bool(request.after_seq) ||
        (request.record_index && (request.after_ts || request.from || request.to || request.pid ||
                                  request.tid || request.cpu || !request.type.empty())) ||
        (request.from && request.to && *request.to < *request.from)) invalid();
    return request;
}

std::string page(Statement &q, int limit, bool incidents) {
    std::string result = "{\"rows\":[", cursor = "null", last;
    for (int i = 0; q.row(); ++i) {
        if (i == limit) { cursor = last; break; }
        if (i) result += ',';
        result += q.text(0);
        last = incidents ? q.text(1) :
            "{\"after_ts\":" + std::to_string(q.number(1)) +
            ",\"after_seq\":" + std::to_string(q.number(2)) + '}';
        if (result.size() > ipc::max_payload - 128) throw ipc::Error(EMSGSIZE, "reply too large");
    }
    return result + "],\"next\":" + cursor + '}';
}
} // namespace

struct Queries::Impl {
    explicit Impl(const fs::path &path) : db(path, SQLITE_OPEN_READONLY) {
        sqlite3_busy_timeout(db.db, 50);
        db.exec("PRAGMA trusted_schema=OFF");
        Statement version(db, "PRAGMA user_version");
        if (!version.row() || version.number(0) < 1 || version.number(0) > 3)
            throw std::runtime_error("unsupported analysis database version");
        schema_version = version.number(0);
    }
    Database db;
    Number schema_version;
};
Queries::Queries(const fs::path &database) : impl(new Impl(database)) {}
Queries::~Queries() = default;

std::string Queries::report(const std::string &incident, bool markdown) {
    return render_report(impl->db, incident, markdown);
}

std::string Queries::run(uint16_t opcode, std::string_view payload) {
    auto &db = impl->db;
    auto deadline = Clock::now() + std::chrono::milliseconds(400);
    sqlite3_progress_handler(db.db, 1000, [](void *p) -> int {
        return Clock::now() >= *static_cast<Clock::time_point *>(p);
    }, &deadline);
    struct Reset {
        sqlite3 *db;
        ~Reset() { sqlite3_progress_handler(db, 0, nullptr, nullptr); }
    } reset{db.db};
    try {
        if (opcode == ipc::get_health) {
            (void)ipc::health_request(ipc::encode({opcode, 0, std::string(payload)}), true, "{}");
            Statement s(db, "SELECT json_object('schema_version',1,'state','offline','incidents',count(*)) FROM incidents");
            s.row();
            return s.text(0);
        }
        if (opcode != ipc::list_incidents && opcode != ipc::get_incident && opcode != ipc::get_timeline &&
            opcode != ipc::get_events && opcode != ipc::get_ipc && opcode != ipc::get_reconstruction)
            throw ipc::Error(ENOTSUP, "unsupported query");
        auto r = parse(db, opcode, payload);
        if (opcode == ipc::get_reconstruction) {
            auto result = render_report(db, r.incident, false, true);
            if (result.size() > ipc::max_payload) throw ipc::Error(EMSGSIZE, "reconstruction too large");
            return result;
        }
        if (opcode == ipc::list_incidents) {
            Statement s(db, R"sql(SELECT json_object('id',id,'trigger',coalesce(json_extract(manifest,'$.child_exit.kind'),
                CASE WHEN json_extract(manifest,'$.manual_signals')>0 THEN 'manual' END),
                 'sha256',sha256,'revision',revision,
                 'scenario',CASE WHEN json_type(manifest,'$.demo')='true' THEN
                   CASE json_extract(manifest,'$.demo_scenario') WHEN 'deadline_miss' THEN 'Missed deadline'
                   ELSE 'Platform demo' END END),json_object('after_id',id)
                FROM incidents WHERE id>? ORDER BY id LIMIT ?)sql");
            s.bind(1, r.after_id);
            s.bind(2, r.limit + 1);
            return page(s, r.limit, true);
        }
        Statement incident(db, "SELECT sha256,parser_version FROM incidents WHERE id=?");
        incident.bind(1, r.incident);
        if (!incident.row()) throw ipc::Error(ENOENT, "incident not found");
        if (opcode == ipc::get_incident) {
            Statement s(db, R"sql(SELECT json_object('id',id,'sha256',sha256,'revision',revision,
                'manifest',json(manifest),'first_ns',(SELECT min(ts_ns) FROM events WHERE incident=id),
                'last_ns',(SELECT max(ts_ns) FROM events WHERE incident=id)) FROM incidents WHERE id=?)sql");
            s.bind(1, r.incident);
            s.row();
            auto result = s.text(0);
            if (result.size() > ipc::max_payload) throw ipc::Error(EMSGSIZE, "incident detail too large");
            return result;
        }
        const bool timeline = opcode == ipc::get_timeline, messages = opcode == ipc::get_ipc;
        // Page on the native timestamp index before decorating rows with derived evidence.
        std::string sql = R"sql(WITH chosen AS MATERIALIZED (
          SELECT * FROM events WHERE incident=?1
            AND (?2 IS NULL OR ts_ns>=?2 OR (type='TRACE_GAP' AND ts_ns IS NULL))
            AND (?3 IS NULL OR ts_ns<=?3 OR (type='TRACE_GAP' AND ts_ns IS NULL))
            AND ((?4 IS NULL OR pid=?4) AND (?5 IS NULL OR tid=?5) AND (?6 IS NULL OR cpu=?6)
                AND (?7 IS NULL OR type=?7))sql";
        // Keep gaps visible on timeline even when a filter would hide their source row.
        sql += timeline ? " OR type='TRACE_GAP')" : ")";
        if (r.record_index) sql += " AND record_index=?13";
        if (r.after_ts) {
            if (*r.after_ts == -1) sql += " AND (ts_ns IS NOT NULL OR record_index>?9)";
            else sql += " AND (ts_ns,record_index)>(?8,?9)";
        } else if (r.from && !timeline) {
            sql += " AND ts_ns>=?2";
        }
        if (timeline) sql += " AND type IN('THREAD_STATE','THREAD_EXIT','TRACE_GAP')";
        if (messages) sql += " AND substr(type,1,4)='IPC_'";
        sql += R"sql( ORDER BY ts_ns,record_index LIMIT ?10)
          SELECT json_object('seq',e.record_index,'record_index',e.record_index,'ts_ns',e.ts_ns,
            'event_id',e.incident||':'||e.record_index,'sha256',?11,'parser_version',?12,
            'cpu',e.cpu,'pid',e.pid,'tid',e.tid,'type',e.type,
            'state',coalesce(CASE WHEN d.kind='schedule' THEN d.value END,nullif(e.state,'')),
            'thread_instance',e.thread_instance,'process_instance',e.process_instance,
            'endpoint',d.endpoint,'end_ns',stop.ts_ns,'latency_ns',CASE WHEN d.value='matched' THEN stop.ts_ns-e.ts_ns END,
            'algorithm_version',d.algorithm_version,'native_header',e.native_header,'low_cycles',e.low_cycles,
            'native_key',e.native_key,)sql";
        sql += impl->schema_version >= 2 ? "'peer_pid',e.peer_pid,'native_scope',nullif(e.native_scope,''),"
                                         : "'peer_pid',NULL,'native_scope',NULL,";
        sql += impl->schema_version >= 3 ? "'task_id',e.task_id,'job_id',e.job_id,'relative_deadline_ns',e.relative_deadline_ns,"
                                         : "'task_id',NULL,'job_id',NULL,'relative_deadline_ns',NULL,";
        if (!timeline && !messages) sql += "'deadline',json(d.value),";
        sql += R"sql('correlation_id',nullif(e.correlation,''),
            'quality',CASE WHEN e.type='TRACE_GAP' THEN 'gap' WHEN e.ts_ns IS NULL THEN 'uncalibrated'
                        WHEN d.kind='deadline' THEN 'observed' ELSE coalesce(d.value,'observed') END),coalesce(e.ts_ns,-1),e.record_index
          FROM chosen e LEFT JOIN evidence d ON d.rowid=(SELECT x.rowid FROM evidence x
             WHERE x.incident=e.incident AND x.source=e.record_index AND )sql";
        sql += timeline ? "x.kind='schedule'" : messages ? "x.kind IN('ipc','ipc_request','ipc_reply')" :
               impl->schema_version >= 3 ? "x.kind='deadline'" : "0";
        sql += " LIMIT 1) LEFT JOIN events stop ON stop.incident=e.incident AND stop.record_index=d.endpoint"
               " ORDER BY e.ts_ns,e.record_index";
        Statement s(db, sql.c_str());
        s.bind(1, r.incident); s.bind(2, r.from); s.bind(3, r.to); s.bind(4, r.pid);
        s.bind(5, r.tid); s.bind(6, r.cpu);
        if (!r.type.empty()) s.bind(7, r.type);
        s.bind(8, r.after_ts); s.bind(9, r.after_seq); s.bind(10, r.limit + 1);
        s.bind(11, incident.text(0)); s.bind(12, incident.number(1));
        if (r.record_index) s.bind(13, r.record_index);
        return page(s, r.limit, false);
    } catch (const ipc::Error &) {
        throw;
    } catch (const std::runtime_error &) {
        auto code = sqlite3_errcode(db.db);
        if (code == SQLITE_INTERRUPT || Clock::now() >= deadline) throw ipc::Error(ETIMEDOUT, "query timed out; narrow the viewport");
        if (code == SQLITE_BUSY || code == SQLITE_LOCKED) throw ipc::Error(EBUSY, "analysis database busy");
        throw;
    }
}
} // namespace iris::client
