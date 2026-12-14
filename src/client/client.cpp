#include "client.hpp"
#include "../daemon/service.hpp"
#include <cerrno>
#include <cstdlib>
#include <system_error>

namespace iris::client {
namespace fs = std::filesystem;
namespace {
std::string payload(const Request &r) {
    std::string out = "{\"limit\":" + std::to_string(r.limit);
    auto text = [&](const char *key, const std::string &value) {
        if (value.empty()) return;
        if (value.size() > 64 || value.find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != value.npos)
            throw ipc::Error(EINVAL, "invalid identifier or event type");
        out += std::string(",\"") + key + "\":\"" + value + '"';
    };
    auto number = [&](const char *key, analysis::Maybe value) {
        if (value) out += std::string(",\"") + key + "\":" + std::to_string(*value);
    };
    text("incident", r.incident); text("after_id", r.after_id); text("type", r.type);
    number("from", r.from); number("to", r.to); number("after_ts", r.after_ts);
    number("after_seq", r.after_seq); number("pid", r.pid); number("tid", r.tid); number("cpu", r.cpu);
    number("record_index", r.record_index);
    return out + '}';
}
} // namespace

struct Client::Impl {
    fs::path workspace;
    std::unique_ptr<Queries> queries;
    ~Impl() {
        queries.reset();
        if (!workspace.empty()) {
            std::error_code ignored;
            fs::remove_all(workspace, ignored);
        }
    }
};

Client::Client(const Source &source) : impl(new Impl) {
    auto db = source.database;
    if (!source.bundle.empty()) {
        if (!db.empty()) throw ipc::Error(EINVAL, "choose a database or bundle, not both");
#ifndef __QNX__
        throw ipc::Error(ENOSYS, "bundle decoding requires QNX; use --db with an imported database");
#else
        auto path = (fs::temp_directory_path() / "iris-offline-XXXXXX").string();
        if (!mkdtemp(path.data())) throw std::system_error(errno, std::generic_category(), "mkdtemp");
        impl->workspace = path;
        db = impl->workspace / "analysis.db";
        import_bundle(db, source.bundle);
#endif
    }
    if (!db.empty()) impl->queries = std::make_unique<Queries>(db);
}
Client::~Client() = default;

std::string Client::query(uint16_t opcode, const Request &request) {
    auto body = opcode == ipc::get_health ? "{}" : payload(request);
    if (impl->queries) return impl->queries->run(opcode, body);
    return ipc::fetch(opcode, body);
}

std::string Client::report(const std::string &incident, bool markdown) {
    if (!impl->queries) throw ipc::Error(EINVAL, "report requires --db FILE or --offline DIR");
    return impl->queries->report(incident, markdown);
}

bool import_bundle(const fs::path &database, const fs::path &bundle) {
#ifndef __QNX__
    (void)database;
    (void)bundle;
    throw ipc::Error(ENOSYS, "bundle decoding requires QNX");
#else
    analysis::Store store(database);
    return store.import(bundle, analysis::decode_native);
#endif
}
} // namespace iris::client
