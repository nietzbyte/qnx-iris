#include "client.hpp"
#include "../core/database.hpp"
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <set>
#include <system_error>
#include <unistd.h>

namespace {
using namespace iris;
constexpr auto usage = R"(usage: irisctl [--db FILE | --offline DIR] COMMAND [--json]
  status
  incidents list [--after-id ID] [--limit N]
  incidents show ID
  events|timeline|ipc ID [--from NS] [--to NS] [--cpu N] [--pid N] [--tid N]
                         [--type TYPE] [--after-ts NS --after-seq N] [--limit N]
  bundle import DIR   (requires --db FILE and the native QNX parser)
  database backup NEW_FILE   (requires --db FILE; never overwrites)
  report ID [--format json|markdown]   (requires --db FILE or --offline DIR)
Output is JSON unless Markdown is requested.)";

[[noreturn]] void bad(const std::string &why) { throw std::invalid_argument(why); }

void backup_database(const analysis::fs::path &source, const analysis::fs::path &destination) {
    namespace fs = analysis::fs;
    using Clock = std::chrono::steady_clock;
    auto check_destination = [&] {
        for (auto suffix : {"", "-wal", "-shm", "-journal"}) {
            if (fs::symlink_status(destination.string() + suffix).type() != fs::file_type::not_found)
                throw ipc::Error(EEXIST, "backup destination or SQLite sidecar already exists");
        }
    };
    check_destination();
    auto deadline = Clock::now() + std::chrono::seconds(60);
    auto bound = [&](analysis::Database &db) {
        db.exec("PRAGMA trusted_schema=OFF");
        sqlite3_progress_handler(db.db, 1000, [](void *context) {
            return int(Clock::now() >= *static_cast<Clock::time_point *>(context));
        }, &deadline);
    };
    analysis::Database input(source, SQLITE_OPEN_READONLY);
    bound(input);
    {
        analysis::Statement version(input, "PRAGMA user_version");
        if (!version.row() || version.number(0) < 1 || version.number(0) > 3)
            throw std::runtime_error("unsupported analysis database version");
        input.exec("SELECT id FROM incidents LIMIT 0; SELECT record_index FROM events LIMIT 0;"
                   "SELECT source FROM evidence LIMIT 0");
    }
    auto directory = (destination.parent_path() / ".iris-backup-XXXXXX").string();
    if (!mkdtemp(directory.data())) throw std::system_error(errno, std::generic_category(), "create backup staging directory");
    struct Cleanup {
        const std::string &directory;
        ~Cleanup() { std::error_code ignored; fs::remove_all(directory, ignored); }
    } cleanup{directory};
    const auto staged = fs::path(directory) / "snapshot.sqlite3";
    // Start with owner-only permissions; VACUUM INTO accepts an existing empty file.
    int fd = open(staged.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "create backup file");
    close(fd);
    {
        analysis::Statement copy(input, "VACUUM main INTO ?");
        const auto name = staged.string();
        copy.bind(1, name);
        copy.row();
    }
    {
        analysis::Database saved(staged, SQLITE_OPEN_READONLY);
        bound(saved);
        analysis::Statement integrity(saved, "PRAGMA integrity_check");
        analysis::Statement references(saved, "PRAGMA foreign_key_check");
        if (!integrity.row() || integrity.text(0) != "ok" || integrity.row() || references.row())
            throw std::runtime_error("backup failed integrity or foreign-key checks");
    }
    fd = open(staged.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "open verified backup");
    int sync_error = fsync(fd) == -1 ? errno : 0;
    if (close(fd) == -1 && !sync_error) sync_error = errno;
    if (sync_error) throw std::system_error(sync_error, std::generic_category(), "sync verified backup");
    check_destination();
    // A same-filesystem hard link publishes the verified file atomically without replacing a name.
    if (link(staged.c_str(), destination.c_str()) == -1)
        throw std::system_error(errno, std::generic_category(), "publish verified backup");
}

int exit_code(int code) {
    if (code == EACCES || code == EPERM) return 4;
    if (code == ENOSYS || code == ENOTSUP || code == ETIMEDOUT || code == EBUSY ||
        code == ESRCH || code == EPIPE || code == ECONNRESET || code == ECONNREFUSED || code == EBADF) return 3;
    return 5;
}

int run(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage << '\n';
        return 0;
    }
    int i = 1;
    auto take = [&]() -> std::string {
        if (i >= argc) bad("missing argument");
        std::string value = argv[i++];
        if (value.empty() || value.rfind("--", 0) == 0) bad("missing argument");
        return value;
    };
    client::Source source;
    if (i < argc && std::string_view(argv[i]) == "--db") { ++i; source.database = take(); }
    else if (i < argc && std::string_view(argv[i]) == "--offline") { ++i; source.bundle = take(); }
    auto cmd = take();
    if (cmd == "database") {
        if (take() != "backup" || source.database.empty()) bad("database backup requires --db FILE");
        auto destination = take();
        if (i < argc && std::string_view(argv[i]) == "--json") ++i;
        if (i != argc) bad("invalid database backup options");
        backup_database(source.database, destination);
        std::cout << "{\"verified\":true}\n";
        return std::cout ? 0 : 5;
    }
    if (cmd == "report") {
        if (source.database.empty() && source.bundle.empty()) bad("report requires --db FILE or --offline DIR");
        auto id = take();
        if (id.size() > 64 || id.find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != id.npos)
            bad("invalid incident ID");
        std::string format = "json";
        if (i < argc && std::string_view(argv[i]) == "--format") { ++i; format = take(); }
        else if (i < argc && std::string_view(argv[i]) == "--json") ++i;
        if ((format != "json" && format != "markdown") || i != argc) bad("invalid report options");
        client::Client service(source);
        std::cout << service.report(id, format == "markdown");
        return std::cout ? 0 : 5;
    }
    client::Request request;
    uint16_t op = 0;
    std::string bundle;
    if (cmd == "status") op = ipc::get_health;
    else if (cmd == "incidents") {
        auto action = take();
        if (action == "list") op = ipc::list_incidents;
        else if (action == "show") { op = ipc::get_incident; request.incident = take(); }
        else bad("unknown incidents command");
    } else if (cmd == "events" || cmd == "timeline" || cmd == "ipc") {
        op = cmd == "events" ? ipc::get_events : cmd == "timeline" ? ipc::get_timeline : ipc::get_ipc;
        request.incident = take();
    } else if (cmd == "bundle" && take() == "import") {
        if (source.database.empty()) bad("bundle import requires --db FILE");
        bundle = take();
    } else bad("unknown command");

    const bool rows = op == ipc::get_events || op == ipc::get_timeline || op == ipc::get_ipc;
    auto number = [&](analysis::Number min) {
        auto s = take();
        analysis::Number n;
        auto end = s.data() + s.size();
        auto result = std::from_chars(s.data(), end, n);
        if (result.ec != std::errc{} || result.ptr != end || n < min) bad("invalid number: " + s);
        return n;
    };
    std::set<std::string> seen;
    while (i < argc) {
        std::string flag = argv[i++];
        if (!seen.insert(flag).second) bad("duplicate option: " + flag);
        if (flag == "--json") continue;
        if (flag == "--limit" && (rows || op == ipc::list_incidents)) {
            auto n = number(1);
            if (n > 64) bad("limit must be between 1 and 64");
            request.limit = static_cast<int>(n);
        } else if (flag == "--after-id" && op == ipc::list_incidents) request.after_id = take();
        else if (flag == "--type" && rows) request.type = take();
        else if (rows) {
            auto *n = flag == "--from" ? &request.from : flag == "--to" ? &request.to :
                      flag == "--after-ts" ? &request.after_ts : flag == "--after-seq" ? &request.after_seq :
                      flag == "--cpu" ? &request.cpu : flag == "--pid" ? &request.pid : flag == "--tid" ? &request.tid : nullptr;
            if (!n) bad("unknown option: " + flag);
            *n = number(flag == "--after-ts" ? -1 : 0);
        } else bad("unknown option: " + flag);
    }
    if (bool(request.after_ts) != bool(request.after_seq)) bad("provide both cursor fields");
    if (request.from && request.to && *request.from > *request.to) bad("inverted time window");
    if (!bundle.empty()) {
        bool imported = client::import_bundle(source.database, bundle);
        std::cout << (imported ? "{\"imported\":true}" : "{\"imported\":false}") << '\n';
    } else {
        client::Client service(source);
        auto result = service.query(op, request);
        std::cout << result << '\n';
    }
    return std::cout ? 0 : 5;
}
} // namespace

int main(int argc, char **argv) try {
    return run(argc, argv);
} catch (const std::invalid_argument &e) {
    std::cerr << "irisctl: " << e.what() << '\n' << usage << '\n';
    return 2;
} catch (const iris::ipc::Error &e) {
    std::cerr << "irisctl: " << e.what() << '\n';
    return e.code == EINVAL ? 2 : exit_code(e.code);
} catch (const std::system_error &e) {
    std::cerr << "irisctl: " << e.what() << '\n';
    const auto code = e.code().value();
    return code == ENOENT && std::string_view(e.what()).rfind("name_open", 0) == 0 ? 3 : exit_code(code);
} catch (const std::exception &e) {
    std::cerr << "irisctl: " << e.what() << '\n';
    return 5;
}
