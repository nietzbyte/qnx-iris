#include "database.hpp"
#include <openssl/evp.h>
#include <array>
#include <charconv>
#include <cerrno>
#include <fcntl.h>
#include <regex>
#include <sys/stat.h>
#include <unistd.h>

namespace iris::analysis {
namespace {
constexpr size_t max_trace = 4 * 1024 * 1024;
struct File {
    explicit File(int handle) : fd(handle) {
        if (fd < 0) throw std::system_error(errno, std::generic_category(), "open evidence");
    }
    ~File() { close(fd); }
    File(const File &) = delete;
    int fd;
};

std::string member(int dir, const char *name, size_t limit) {
    File f(openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat st{};
    if (fstat(f.fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        static_cast<std::uintmax_t>(st.st_size) > limit)
        throw std::runtime_error("invalid evidence member size or type");
    std::string data(st.st_size, '\0');
    size_t offset = 0;
    while (offset < data.size()) {
        auto n = read(f.fd, data.data() + offset, data.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("incomplete evidence");
        offset += n;
    }
    char extra;
    if (read(f.fd, &extra, 1) != 0) throw std::runtime_error("evidence changed during read");
    return data;
}

std::string digest(const std::string &data) {
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    if (EVP_Digest(data.data(), data.size(), hash, &length, EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("SHA-256 unavailable");
    const char hex[] = "0123456789abcdef";
    std::string out;
    for (unsigned i = 0; i < length; ++i) {
        out += hex[hash[i] >> 4];
        out += hex[hash[i] & 15];
    }
    return out;
}

Events parse_verified(const std::string &bytes, Decoder decode) {
    // libtraceparser takes a pathname. Decode the exact bytes that were hashed.
    char path[] = "/tmp/iris-parse-XXXXXX";
    File temp(mkstemp(path));
    struct Cleanup {
        char *name;
        ~Cleanup() { unlink(name); }
    } cleanup{path};
    size_t pos = 0;
    while (pos < bytes.size()) {
        auto n = write(temp.fd, bytes.data() + pos, bytes.size() - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("cannot stage verified trace");
        pos += n;
    }
    return decode(path);
}

Number decimal(const std::string &text) {
    Number result = 0;
    auto r = std::from_chars(text.data(), text.data() + text.size(), result);
    if (r.ec != std::errc{} || r.ptr != text.data() + text.size() || result < 0 ||
        std::to_string(result) != text)
        throw std::runtime_error("invalid monotonic timestamp");
    return result;
}

void validate(Database &db, const std::string &manifest, const std::string &id, const std::string &sha,
              size_t size) {
    if (manifest.find('\0') != std::string::npos) throw std::runtime_error("invalid manifest encoding");
    Statement q(db, R"sql(
      SELECT json_valid(?1) AND ?2=json_extract(?1,'$.incident_id') AND json_type(?1)='object'
       AND json_type(?1,'$.schema_version')='integer' AND json_extract(?1,'$.schema_version')=1
       AND json_extract(?1,'$.trace')='trace.kev' AND json_extract(?1,'$.sha256')=?3
       AND json_type(?1,'$.bytes')='integer' AND json_extract(?1,'$.bytes')=?4
       AND json_extract(?1,'$.capture_mode')='ring' AND json_extract(?1,'$.clock_domain')='target-monotonic'
       AND json_type(?1,'$.armed_ns')='text' AND json_type(?1,'$.trigger_ns')='text'
       AND json_type(?1,'$.stop_requested_ns')='text' AND json_type(?1,'$.previous_stop_requested_ns') IN ('text','null')
       AND json_type(?1,'$.actual_pretrigger_ns') IN ('text','null')
       AND json_type(?1,'$.pre_trigger_seconds_target')='integer' AND json_extract(?1,'$.pre_trigger_seconds_target')>=0
       AND json_type(?1,'$.drop_markers') IN ('integer','null') AND coalesce(json_extract(?1,'$.drop_markers'),0)>=0
       AND json_type(?1,'$.missed_triggers_total')='integer' AND json_extract(?1,'$.missed_triggers_total')>=0
       AND json_type(?1,'$.manual_signals')='integer' AND json_extract(?1,'$.manual_signals')>=0
       AND (json_type(?1,'$.child_exit')='null' OR
         (json_extract(?1,'$.child_exit.kind')='abnormal_exit' AND json_type(?1,'$.child_exit.pid')='integer'
         AND json_extract(?1,'$.child_exit.pid')>0 AND json_type(?1,'$.child_exit.signal')='integer'
         AND json_extract(?1,'$.child_exit.signal')>0 AND json_type(?1,'$.child_exit.wait_status')='integer'))
       AND NOT EXISTS(SELECT 1 FROM json_tree(?1) GROUP BY parent,key HAVING count(*)>1),
       json_extract(?1,'$.armed_ns'),json_extract(?1,'$.trigger_ns'),json_extract(?1,'$.stop_requested_ns'),
       json_extract(?1,'$.previous_stop_requested_ns'),json_extract(?1,'$.actual_pretrigger_ns'),
       json_type(?1,'$.previous_stop_requested_ns'),json_type(?1,'$.actual_pretrigger_ns')
    )sql");
    q.bind(1, manifest);
    q.bind(2, id);
    q.bind(3, sha);
    q.bind(4, Number(size));
    if (!q.row() || q.number(0) != 1)
        throw std::runtime_error("invalid recorder v1 manifest or trace checksum");
    auto armed = decimal(q.text(1)), trigger = decimal(q.text(2)), stop = decimal(q.text(3));
    if (trigger < armed || stop < trigger || (q.text(6) == "text" && decimal(q.text(4)) > armed))
        throw std::runtime_error("inconsistent manifest window");
    if (q.text(7) == "text") decimal(q.text(5));
}

constexpr const char *schema = R"sql(
 CREATE TABLE incidents(id TEXT PRIMARY KEY, sha256 TEXT NOT NULL, manifest TEXT NOT NULL,
   artifact_path TEXT NOT NULL, parser_version INTEGER NOT NULL, revision INTEGER NOT NULL);
 CREATE TABLE events(incident TEXT NOT NULL REFERENCES incidents(id), record_index INTEGER NOT NULL,
   ts_ns INTEGER, cpu INTEGER NOT NULL, type TEXT NOT NULL, state TEXT, pid INTEGER, tid INTEGER,
   process_instance INTEGER, thread_instance INTEGER, native_key INTEGER, correlation TEXT,
   native_header INTEGER NOT NULL, low_cycles INTEGER NOT NULL,
   peer_pid INTEGER, native_scope TEXT, task_id INTEGER, job_id INTEGER, relative_deadline_ns INTEGER,
   PRIMARY KEY(incident,record_index));
 CREATE INDEX events_by_time ON events(incident,ts_ns,record_index);
 CREATE TABLE evidence(incident TEXT NOT NULL, source INTEGER NOT NULL, endpoint INTEGER, kind TEXT NOT NULL,
   value TEXT NOT NULL, algorithm_version INTEGER NOT NULL,
   FOREIGN KEY(incident,source) REFERENCES events(incident,record_index),
   FOREIGN KEY(incident,endpoint) REFERENCES events(incident,record_index));
 PRAGMA user_version=3;
)sql";
} // namespace

struct Store::Impl {
    explicit Impl(const fs::path &p) : db(p) {}
    Database db;
};
Store::Store(const fs::path &path) : impl(new Impl(path)) {
    auto &db = impl->db;
    try {
        db.exec("PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA max_page_count=65536; BEGIN "
                "IMMEDIATE");
        Statement version(db, "PRAGMA user_version");
        version.row();
        auto schema_version = version.number(0);
        if (schema_version == 0)
            db.exec(schema);
        else if (schema_version == 1 || schema_version == 2) {
            if (schema_version == 1)
                db.exec("ALTER TABLE events ADD COLUMN peer_pid INTEGER;"
                        "ALTER TABLE events ADD COLUMN native_scope TEXT;");
            db.exec("ALTER TABLE events ADD COLUMN task_id INTEGER;"
                    "ALTER TABLE events ADD COLUMN job_id INTEGER;"
                    "ALTER TABLE events ADD COLUMN relative_deadline_ns INTEGER;"
                    "PRAGMA user_version=3;");
        } else if (schema_version != 3)
            throw std::runtime_error("unsupported database version");
        db.exec("CREATE INDEX IF NOT EXISTS evidence_by_source ON evidence(incident,source,kind); COMMIT");
    } catch (...) {
        delete impl;
        throw;
    }
}
Store::~Store() { delete impl; }

bool Store::import(const fs::path &directory, Decoder decode) {
    auto id = directory.filename().string();
    static const std::regex format("incident-[A-Za-z0-9]{6}");
    if (!std::regex_match(id, format)) throw std::runtime_error("invalid incident ID");
    File dir(open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    auto manifest = member(dir.fd, "manifest.json", 65536);
    auto raw = member(dir.fd, "trace.kev", max_trace);
    auto sha = digest(raw);
    auto &db = impl->db;
    validate(db, manifest, id, sha, raw.size());
    db.exec("BEGIN IMMEDIATE");
    try {
        Statement existing(db, "SELECT sha256,manifest FROM incidents WHERE id=?");
        existing.bind(1, id);
        if (existing.row()) {
            if (existing.text(0) != sha || existing.text(1) != manifest)
                throw std::runtime_error("incident identity conflict");
            db.exec("COMMIT");
            return false;
        }
        auto events = parse_verified(raw, decode);
        if (events.empty()) throw std::runtime_error("trace contains no supported records");
        auto timeline = reconstruct(events);
        Statement incident(db, "INSERT INTO incidents(id,sha256,manifest,artifact_path,parser_version,revision) "
                               "VALUES(?,?,?,?,2,1)");
        incident.bind(1, id);
        incident.bind(2, sha);
        incident.bind(3, manifest);
        incident.bind(4, fs::absolute(directory / "trace.kev").string());
        incident.insert();
        Statement insert(db,
                         "INSERT INTO events(incident,record_index,ts_ns,cpu,type,state,pid,tid,"
                         "process_instance,thread_instance,native_key,correlation,native_header,low_cycles,"
                         "peer_pid,native_scope,task_id,job_id,relative_deadline_ns) "
                         "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
        for (size_t i = 0; i < events.size(); ++i) {
            auto &e = events[i];
            insert.bind(1, id);
            insert.bind(2, e.index);
            insert.bind(3, e.ns);
            insert.bind(4, e.cpu);
            insert.bind(5, e.type);
            insert.bind(6, e.state);
            insert.bind(7, e.pid);
            insert.bind(8, e.tid);
            insert.bind(9, timeline.instances[i].process);
            insert.bind(10, timeline.instances[i].thread);
            insert.bind(11, e.native_key);
            insert.bind(12, e.correlation);
            insert.bind(13, e.header);
            insert.bind(14, e.low_cycles);
            insert.bind(15, e.peer);
            insert.bind(16, e.native_scope);
            insert.bind(17, e.task_id);
            insert.bind(18, e.job_id);
            insert.bind(19, e.relative_deadline_ns);
            insert.insert();
        }
        Statement derived(db, "INSERT INTO evidence VALUES(?,?,?,?,?,1)");
        for (auto &f : timeline.findings) {
            derived.bind(1, id);
            derived.bind(2, f.source);
            derived.bind(3, f.end);
            derived.bind(4, f.kind);
            derived.bind(5, f.value);
            derived.insert();
        }
        db.exec("COMMIT");
        return true;
    } catch (...) {
        db.exec("ROLLBACK");
        throw;
    }
}
std::string Store::health() {
    Statement s(impl->db, "SELECT count(*) FROM incidents");
    s.row();
    return "{\"schema_version\":1,\"incidents\":" + std::to_string(s.number(0)) + "}";
}
void Store::write_events(const std::string &id, std::ostream &out) {
    Statement s(impl->db, R"sql(
      SELECT json_object('schema_version',1,'session_id',incident,'boot_id',NULL,
        'event_id',incident||':'||record_index,'seq',record_index,'ts_ns',CAST(ts_ns AS TEXT),
        'clock_domain','sat-cycles','cpu',cpu,'pid',pid,'tid',tid,
        'process_instance_id',incident||':p:'||process_instance,
        'thread_instance_id',incident||':t:'||thread_instance,'type',type,
        'correlation_id',nullif(correlation,''),
        'payload',json_object('state',nullif(state,''),'native_key',native_key,
          'native_scope',nullif(native_scope,''),'peer_pid',peer_pid,'task_id',task_id,'job_id',job_id,
          'relative_deadline_ns',CAST(relative_deadline_ns AS TEXT)),
        'source',json_object('artifact_id',sha256,'record_index',record_index,
          'parser_version',parser_version,'native_header',native_header,'low_cycles',low_cycles),
        'quality',CASE WHEN type='TRACE_GAP' THEN 'gap' WHEN ts_ns IS NULL THEN 'uncalibrated'
                        ELSE 'observed' END)
      FROM events JOIN incidents ON events.incident=incidents.id WHERE incident=?
      ORDER BY record_index
    )sql");
    s.bind(1, id);
    while (s.row())
        out << s.text(0) << '\n';
    if (!out) throw std::runtime_error("writing normalized events failed");
}
} // namespace iris::analysis
