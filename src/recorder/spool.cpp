#include "spool.hpp"

#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __QNX__
#include <sys/trace.h>
#include <sys/traceparser.h>
#endif

namespace iris {
namespace {
constexpr std::uintmax_t manifest_reserve = 4096;
constexpr std::uintmax_t min_trace = 65536;
constexpr std::uintmax_t max_trace = 4 * 1024 * 1024;

std::string sha256(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!input || !ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("cannot start trace checksum");
    std::array<char, 32768> block;
    while (input) {
        input.read(block.data(), block.size());
        if (EVP_DigestUpdate(ctx.get(), block.data(), input.gcount()) != 1)
            throw std::runtime_error("trace checksum update failed");
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    if (!input.eof() || input.bad() || EVP_DigestFinal_ex(ctx.get(), digest, &length) != 1)
        throw std::runtime_error("cannot finish trace checksum");
    std::ostringstream result;
    for (unsigned i = 0; i < length; ++i)
        result << std::hex << std::setfill('0') << std::setw(2) << unsigned(digest[i]);
    return result.str();
}

#ifdef __QNX__
int count_event(traceparser_state*, void* context, unsigned, unsigned, unsigned*, unsigned) {
    ++*static_cast<std::uint64_t*>(context);
    return 0;
}

std::string drop_markers(const fs::path& trace) {
    auto* parser = traceparser_init(nullptr);
    if (!parser) throw std::runtime_error("traceparser_init failed");
    std::uint64_t buffers = 0, ends = 0, drops = 0;
    bool valid = traceparser_cs(parser, &buffers, count_event, _NTO_TRACE_CONTROL,
                                _NTO_TRACE_CONTROLBUFFER) == 0 &&
                 traceparser_cs(parser, &ends, count_event, _NTO_TRACE_CONTROL,
                                _NTO_TRACE_CONTROLBUFFEREND) == 0 &&
                 traceparser_cs(parser, &drops, count_event, _NTO_TRACE_CONTROL,
                                _NTO_TRACE_CONTROLDROPPED) == 0 &&
                 traceparser(parser, nullptr, trace.c_str()) == 0 && buffers > 0 && buffers == ends;
    traceparser_destroy(&parser);
    if (!valid) throw std::runtime_error("invalid native trace or incomplete buffer boundaries");
    return std::to_string(drops);
}
#else
std::string drop_markers(const fs::path&) { return "null"; }
#endif
}

Capture reserve_capture(const fs::path& spool, std::uintmax_t quota) {
    fs::create_directories(spool);
    auto remaining = quota;
    for (const auto& entry : fs::recursive_directory_iterator(spool)) {
        if (fs::is_regular_file(entry.symlink_status())) {
            remaining -= std::min(remaining, entry.file_size());
        } else {
            // Bound metadata growth even when an interrupted session leaves an empty directory.
            remaining -= std::min(remaining, manifest_reserve);
        }
    }
    const auto disk = fs::space(spool);
    remaining = std::min(remaining, disk.available);
    if (remaining < min_trace + 2 * manifest_reserve)
        throw std::runtime_error("spool quota or free space exhausted");
    // Reserve space for the manifest before passing a hard byte limit to tracelogger.
    const auto limit = std::min(max_trace, remaining - 2 * manifest_reserve);
    for (;;) {
        std::string stage = (spool / ".stage-XXXXXX").string();
        if (!mkdtemp(stage.data()))
            throw std::system_error(errno, std::generic_category(), "create capture directory");
        // Both an in-flight and a published capture must have unique identities.
        if (!fs::exists(spool / ("incident-" + stage.substr(stage.size() - 6))))
            return {stage, limit};
        fs::remove(stage);
    }
}

void seal(const Capture& c) {
    auto trace = c.stage / "trace.kev";
    auto bytes = fs::file_size(trace);
    if (!bytes || bytes >= c.limit)
        throw std::runtime_error("empty trace or trace reached capture limit");
    auto drops = drop_markers(trace);
    auto checksum = sha256(trace);
    auto id = "incident-" + c.stage.filename().string().substr(7);
    auto temp = c.stage / "manifest.tmp";
    std::ofstream manifest(temp, std::ios::trunc);
    manifest.exceptions(std::ios::badbit | std::ios::failbit);
    manifest << "{\n  \"schema_version\":1, \"incident_id\":\"" << id
             << "\", \"trace\":\"trace.kev\",\n  \"bytes\":" << bytes
             << ", \"sha256\":\"" << checksum << "\",\n  \"capture_mode\":\"ring\", "
             << "\"clock_domain\":\"target-monotonic\",\n  \"armed_ns\":\"" << c.armed_ns
             << "\", \"trigger_ns\":\"" << c.triggered_ns << "\", \"stop_requested_ns\":\""
             << c.stopped_ns << "\",\n  \"previous_stop_requested_ns\":";
    if (c.previous_stop_ns) manifest << '"' << c.previous_stop_ns << '"';
    else manifest << "null";
    manifest << ", \"pre_trigger_seconds_target\":" << c.pre_target
             << ", \"actual_pretrigger_ns\":null, \"drop_markers\":" << drops
             << ",\n  \"missed_triggers_total\":" << c.missed_triggers
             << ", \"manual_signals\":" << c.manual_signals << ", \"child_exit\":";
    if (c.child_pid)
        manifest << "{\"kind\":\"abnormal_exit\",\"pid\":" << c.child_pid
                 << ",\"wait_status\":" << c.wait_status
                 << ",\"signal\":" << WTERMSIG(c.wait_status) << '}';
    else manifest << "null";
    if (c.trigger_unix_seconds > 0) manifest << ",\n  \"trigger_unix_seconds\":" << c.trigger_unix_seconds;
    manifest << "\n}\n";
    manifest.close();
    fs::rename(temp, c.stage / "manifest.json");
    fs::rename(c.stage, c.stage.parent_path() / id);
}
}
