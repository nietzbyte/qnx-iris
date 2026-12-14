#pragma once
#include "../core/analysis.hpp"
#include "../daemon/protocol.hpp"
#include <memory>

namespace iris::client {
struct Source { std::filesystem::path database, bundle; };
struct Request {
    std::string incident, after_id, type;
    analysis::Maybe from, to, after_ts, after_seq, pid, tid, cpu, record_index;
    int limit = 32;
};

class Client {
  public:
    explicit Client(const Source &source);
    ~Client();
    std::string query(uint16_t opcode, const Request &request = {});
    std::string report(const std::string &incident, bool markdown);
  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// Used by the native daemon and by the offline adapter. The DB is read-only.
class Queries {
  public:
    explicit Queries(const std::filesystem::path &database);
    ~Queries();
    std::string run(uint16_t opcode, std::string_view payload);
    std::string report(const std::string &incident, bool markdown);
  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

bool import_bundle(const std::filesystem::path &database, const std::filesystem::path &bundle);
} // namespace iris::client
