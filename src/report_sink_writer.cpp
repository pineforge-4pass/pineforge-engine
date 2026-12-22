#include "report_sink_writer.hpp"
#include "report_value_invalid.hpp"
#include "sha256.hpp"

#include <pineforge/version.h>
#include <pineforge/detail/scratch_file.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <system_error>
#if defined(__linux__)
#include <pineforge/detail/scratch_directory.hpp>
#include <sys/vfs.h>
#endif
#include <unistd.h>

namespace pineforge {
namespace report_sink {
namespace {

constexpr std::int64_t safe_integer = INT64_C(9007199254740991);
constexpr std::size_t max_line = CacheDefaults::TextWindows::run_name_bytes;
constexpr std::size_t io_window = 64 * 1024;
constexpr std::size_t io_alignment = 4096;
constexpr std::array<char, 7> tags{{'E', 'T', 'O', 'V', 'K', 'X', 'H'}};

[[noreturn]] void invalid(const char* message) {
    throw WriterError(WriterFailure::invalid_input, message);
}

// The existing wire contract bounds a line, including LF, to 1 MiB.
// Reserve that scratch once, and check before copying each field.
struct Line {
    std::array<char, max_line> bytes{};
    std::size_t used = 0;
    void clear() noexcept { used = 0; }
    void append(std::string_view value) {
        if (value.size() >= bytes.size() - used)
            invalid("report sink line exceeds 1 MiB including LF");
        // A valid multi-byte scalar may overlap its staged raw spelling.
        if (!value.empty()) std::memmove(bytes.data() + used, value.data(), value.size());
        used += value.size();
    }
    void append(char value) { append(std::string_view(&value, 1)); }
    std::string_view view() const { return {bytes.data(), used}; }
};

template<class Out>
void integer(Out& out, std::int64_t value) {
    if (value < -safe_integer || value > safe_integer)
        invalid("report sink i64 exceeds the exact JSON integer bound");
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec != std::errc{}) invalid("report sink integer conversion failed");
    out.append(std::string_view(buffer, static_cast<std::size_t>(result.ptr - buffer)));
}

template<class Out>
void unsigned_integer(Out& out, std::uint64_t value) {
    if (value > static_cast<std::uint64_t>(safe_integer))
        invalid("report sink u64 exceeds the exact JSON integer bound");
    integer(out, static_cast<std::int64_t>(value));
}

template<class Out>
void real(Out& out, double value) {
    if (std::isnan(report::number(value))) { out.append("null"); return; }
    char buffer[64];
    const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                         std::chars_format::scientific);
    if (converted.ec != std::errc{})
        invalid("report sink shortest scientific conversion failed");
    const std::string_view text(buffer, static_cast<std::size_t>(converted.ptr - buffer));
    const auto exponent_at = text.find('e');
    if (exponent_at == std::string_view::npos) invalid("report sink scientific exponent is absent");
    const bool negative = text.front() == '-';
    std::array<char, 24> digits{};
    std::size_t count = 0;
    for (std::size_t i = negative ? 1 : 0; i < exponent_at; ++i)
        if (text[i] != '.') digits[count++] = text[i];
    int exponent = 0;
    for (std::size_t i = exponent_at + 2; i < text.size(); ++i)
        exponent = 10 * exponent + (text[i] - '0');
    if (text[exponent_at + 1] == '-') exponent = -exponent;
    if (negative) out.append('-');
    if (exponent >= -4 && exponent < 16) {
        const int point = exponent + 1;
        if (point <= 0) {
            out.append("0.");
            for (int i = 0; i < -point; ++i) out.append('0');
            out.append(std::string_view(digits.data(), count));
        } else if (static_cast<std::size_t>(point) >= count) {
            out.append(std::string_view(digits.data(), count));
            for (auto i = count; i < static_cast<std::size_t>(point); ++i) out.append('0');
            out.append(".0");
        } else {
            out.append(std::string_view(digits.data(), static_cast<std::size_t>(point)));
            out.append('.');
            out.append(std::string_view(digits.data() + point, count - point));
        }
    } else {
        out.append(digits[0]);
        if (count > 1) {
            out.append('.');
            out.append(std::string_view(digits.data() + 1, count - 1));
        }
        out.append(exponent < 0 ? "e-" : "e+");
        const int magnitude = exponent < 0 ? -exponent : exponent;
        if (magnitude < 10) out.append('0');
        integer(out, magnitude);
    }
}

template<class Out>
void string_body(Out& out, std::string_view utf8) {
    static constexpr char hex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < utf8.size();) {
        const auto byte = static_cast<unsigned char>(utf8[i]);
        if (byte < 0x20) {
            const char escaped[] = {'\\', 'u', '0', '0', hex[byte >> 4], hex[byte & 15]};
            out.append(std::string_view(escaped, sizeof(escaped)));
            ++i;
        } else if (byte < 0x80) {
            if (byte == '"' || byte == '\\') out.append('\\');
            out.append(static_cast<char>(byte));
            ++i;
        } else {
            std::size_t length = 0;
            if (byte >= 0xc2 && byte <= 0xdf) length = 2;
            else if (byte >= 0xe0 && byte <= 0xef) length = 3;
            else if (byte >= 0xf0 && byte <= 0xf4) length = 4;
            bool valid = length != 0 && length <= utf8.size() - i;
            for (std::size_t j = 1; valid && j < length; ++j) {
                const auto next = static_cast<unsigned char>(utf8[i + j]);
                valid = next >= 0x80 && next <= 0xbf;
            }
            if (valid) {
                const auto second = static_cast<unsigned char>(utf8[i + 1]);
                if ((byte == 0xe0 && second < 0xa0) || (byte == 0xed && second >= 0xa0)
                        || (byte == 0xf0 && second < 0x90) || (byte == 0xf4 && second >= 0x90))
                    valid = false;
            }
            if (valid) { out.append(utf8.substr(i, length)); i += length; }
            else { out.append("\xef\xbf\xbd"); ++i; }
        }
    }
}

template<class Out>
void string(Out& out, std::string_view utf8) {
    out.append('"');
    string_body(out, utf8);
    out.append('"');
}

void wire_string(Line& out, std::string_view value) {
    if (value.size() >= max_line) invalid("report sink string exceeds the line bound");
    string(out, value);
}

void wire_field(Line& out, const TradeFieldReader& fields, report::TradeTextV1 field) {
    // Use the unused tail of the existing line for raw bytes. The escaped
    // spelling never shrinks. Count even a field that cannot fit so the
    // existing raw-field and cumulative-line errors keep their precedence.
    std::size_t length = 0;
    fields(field, [&](std::string_view part) {
        if (part.size() >= max_line - length) invalid("report sink string exceeds the line bound");
        if (!part.empty() && length + part.size() <= max_line - out.used)
            std::memcpy(out.bytes.data() + out.used + length, part.data(), part.size());
        length += part.size();
    });
    if (length >= max_line - out.used) invalid("report sink line exceeds 1 MiB including LF");
    const auto* start = out.bytes.data() + out.used;
    struct Count {
        std::size_t size = 2;
        void append(std::string_view text) { size += text.size(); }
        void append(char) { ++size; }
    } count;
    string_body(count, {start, length});
    if (count.size >= max_line - out.used) invalid("report sink line exceeds 1 MiB including LF");
    // Leave enough space before the first input byte for *all* expansion
    // and both quotes. The output cursor cannot catch unread input.
    char* raw = out.bytes.data() + out.used + count.size - length;
    std::memmove(raw, start, length);
    string(out, {raw, length});
}

struct Column { std::string_view field, type, unit; };
constexpr Column equity_columns[] = {
    {"time_ms", "i64", "unix_ms"}, {"equity", "f64?", "account_ccy"},
    {"open_profit", "f64?", "account_ccy"},
};
constexpr Column trade_columns[] = {
    {"n", "i64", ""}, {"side", "str", ""},
    {"entry_time", "i64", "unix_ms"}, {"exit_time", "i64", "unix_ms"},
    {"entry_price", "f64?", "quote_ccy"}, {"exit_price", "f64?", "quote_ccy"},
    {"qty", "f64?", "qty"}, {"pnl", "f64?", "account_ccy"}, {"pnl_pct", "f64?", "percent"},
    {"max_runup", "f64?", "account_ccy"}, {"max_drawdown", "f64?", "account_ccy"},
    {"commission", "f64?", "account_ccy"}, {"entry_bar_index", "i64", "script_bar"},
    {"exit_bar_index", "i64", "script_bar"}, {"open_at_end", "bool", ""},
    {"entry_incarnation", "u64", ""}, {"close_cause", "i64", ""},
    {"entry_id", "str", ""}, {"exit_id", "str", ""}, {"exit_comment", "str", ""},
    {"entry_commission", "f64?", "account_ccy"},
};
constexpr Column event_columns[] = {
    {"sequence", "u64", ""}, {"output_index", "i64", ""}, {"bar_index", "i64", ""},
    {"bar_open_ms", "i64?", "unix_ms"}, {"bar_close_ms", "i64?", "unix_ms"},
    {"ordinal_in_bar", "i64", ""}, {"phase", "i64", ""}, {"confirmed", "i64", ""},
    {"value", "f64?", ""}, {"message_hash64", "hex64", ""}, {"message", "str?", ""},
};
constexpr Column trace_columns[] = {
    {"timestamp", "i64", "unix_ms"}, {"bar_index", "i64", ""},
    {"name", "str", ""}, {"value", "f64?", ""},
};

bool enabled(char tag, const RecordSet& records) {
    if (tag == 'O' || tag == 'V' || tag == 'K') return records.outputs;
    if (tag == 'X') return records.trace;
    if (tag == 'H') return records.hashes;
    return true;
}

template<class Emit>
void columns(char tag, const RecordSet& records, Emit emit) {
    switch (tag) {
    case 'E': for (const auto& column : equity_columns) emit(column); break;
    case 'T': for (const auto& column : trade_columns) emit(column); break;
    case 'V': for (const auto& column : event_columns) emit(column); break;
    case 'X': for (const auto& column : trace_columns) emit(column); break;
    case 'H': emit(Column{"hash", "hex64", ""}); break;
    case 'O':
        emit(Column{"row", "i64", ""});
        emit(Column{"open_ms", "i64?", "unix_ms"});
        emit(Column{"close_ms", "i64?", "unix_ms"});
        break;
    }
    if (tag == 'O' || tag == 'K') {
        const auto count = tag == 'O' ? records.series_slots : records.constant_count;
        for (std::int64_t i = 0; i < count; ++i) {
            char name[32];
            name[0] = tag == 'O' ? 'v' : 'c';
            const auto end = std::to_chars(name + 1, name + sizeof(name), i);
            if (end.ec != std::errc{}) invalid("report sink integer conversion failed");
            emit(Column{std::string_view(name, static_cast<std::size_t>(end.ptr - name)), "f64?", ""});
        }
    }
}

void header(Line& line, const RecordSet& records) {
    if (records.series_slots < 0 || records.constant_count < 0
            || records.series_slots > static_cast<std::int64_t>(max_line)
            || records.constant_count > static_cast<std::int64_t>(max_line))
        invalid("report sink descriptor count exceeds the line bound");
    if (line.used == max_line) invalid("report sink string exceeds the line bound");
    line.append(",\"engine\":"); string(line, PINEFORGE_VERSION_STRING);
    line.append(",\"records\":[");
    bool first_record = true;
    for (const char tag : tags) {
        if (!enabled(tag, records)) continue;
        if (!first_record) line.append(',');
        first_record = false;
        line.append("{\"type\":\""); line.append(tag); line.append('"');
        const char* keys[] = {",\"fields\":[", ",\"types\":[", ",\"units\":["};
        for (unsigned list = 0; list < 3; ++list) {
            line.append(keys[list]);
            bool first = true;
            columns(tag, records, [&](const Column& column) {
                if (!first) line.append(',');
                first = false;
                string(line, list == 0 ? column.field : list == 1 ? column.type : column.unit);
            });
            line.append(']');
        }
        line.append('}');
    }
    line.append("]}");
}

void nullable_time(Line& line, std::int64_t time) {
    if (time == INT64_MIN) line.append("null");
    else integer(line, time);
}

void hash64(Line& line, std::uint64_t value) {
    static constexpr char digits[] = "0123456789abcdef";
    char text[] = "\"0000000000000000\"";
    for (int i = 16; i > 0; --i) {
        text[i] = digits[value & 15];
        value >>= 4;
    }
    line.append(std::string_view(text, 18));
}

void append_values(Line& line, const LineWriter::ValueAt& values, std::int64_t count,
                   std::int64_t expected) {
    if (count != expected || count < 0 || (count > 0 && !values))
        invalid("report sink values differ from the header field count");
    for (std::int64_t i = 0; i < count; ++i) { line.append(','); real(line, values(i)); }
    line.append(']');
}

// Only the standalone public helpers return owning strings. The writer uses
// the same formatters directly with its fixed Line instead.
struct StringOutput {
    std::string value;
    void append(std::string_view text) { value.append(text.data(), text.size()); }
    void append(char text) { value += text; }
};
} // namespace

std::string f64(double value) {
    StringOutput out;
    real(out, value);
    return std::move(out.value);
}

std::string escaped_string(std::string_view utf8) {
    StringOutput out;
    string(out, utf8);
    return std::move(out.value);
}

void visit_escaped_string(std::string_view utf8, std::size_t window_bytes,
                          const std::function<void(std::string_view)>& visit) {
    struct Output {
        const std::function<void(std::string_view)>& visit;
        std::size_t width;
        std::array<char, CacheDefaults::TextWindows::chunk_bytes> data{};
        std::size_t used = 0;
        void flush() {
            if (used) visit({data.data(),used});
            used = 0;
        }
        void append(char c) {
            data[used++] = c;
            if (used == width) flush();
        }
        void append(std::string_view bytes) {
            for (const auto c : bytes) append(c);
        }
    } out{visit, std::clamp<std::size_t>(window_bytes, 1, CacheDefaults::TextWindows::chunk_bytes)};
    string(out,utf8);
    out.flush();
}

struct LineWriter::State {
    enum class Phase { configured, writing, complete, failed };
    std::string path;
    int descriptor = -1;
    std::unique_ptr<detail::WorkFiles::File> counted; // our own file, where the run has a limit
    bool borrowed = false, socket = false;
    Phase phase = Phase::configured;
    RecordSet records{};
    Trailer trailer{};
    // Output-only provenance beside the existing trailer/hash. No trading
    // decision or broker-state hash reads this bounded record fold.
    pf_report_sink_diagnostics_v1 diagnostics{};
    Sha256 hash;
    Line scratch;
    std::array<char, io_window + io_alignment - 1> storage{};
    char* buffer;
    std::size_t used = 0;
    off_t offset = 0;
    bool unsynced = false, has_equity_time = false;
    std::int64_t equity_time = 0;

    // Stage the copied name directly in the already allocated header line.
    // Reserve the two terminal used counts for the two existing header
    // errors. A companion discards this prefix before encoding its header.
    void stage_name(const char* name) {
        const auto n = name ? ::strnlen(name, max_line) : 0;
        if (n == max_line) {
            scratch.used = max_line;
            return;
        }
        scratch.append("{\"schema\":\"pf-report-sink\",\"version\":1,\"run_id\":");
        struct Prefix {
            Line& line;
            void append(std::string_view bytes) {
                if (bytes.size() >= max_line - line.used) line.used = max_line - 1;
                else line.append(bytes);
            }
            void append(char c) { append(std::string_view(&c, 1)); }
        } prefix{scratch};
        string(prefix, std::string_view(name ? name : "", n));
    }

    explicit State(const pf_report_sink_v1& sink) {
        if (sink.struct_size != sizeof(pf_report_sink_v1) || sink.version != 1
                || !sink.path || !*sink.path)
            invalid("invalid report sink descriptor");
        path.assign(sink.path, ::strnlen(sink.path, CacheDefaults::TextWindows::path_bytes));
        stage_name(sink.run_id);
        const auto address = reinterpret_cast<std::uintptr_t>(storage.data());
        buffer = reinterpret_cast<char*>((address + io_alignment - 1) & ~(io_alignment - 1));
    }

    explicit State(const pf_report_sink_fd_v1& sink) {
        if (sink.struct_size != sizeof(pf_report_sink_fd_v1) || sink.version != 1
                || sink.fd < 0)
            invalid("invalid report sink fd descriptor");
        descriptor = sink.fd;
        borrowed = true;
        stage_name(sink.run_id);
        const auto address = reinterpret_cast<std::uintptr_t>(storage.data());
        buffer = reinterpret_cast<char*>((address + io_alignment - 1) & ~(io_alignment - 1));
    }

    ~State() {
        // Resource release only: abandoned buffered bytes never cause a
        // successful trailer or an unchecked destructor-time write.
        if (!borrowed && descriptor >= 0) { counted.reset(); ::close(descriptor); }
    }
    void require_writing() const {
        if (phase != Phase::writing)
            throw WriterError(WriterFailure::invalid_state, "report sink is not accepting records");
    }
    void fail() noexcept {
        if (phase != Phase::complete) { phase = Phase::failed; used = 0; }
    }
    std::size_t admit(std::size_t bytes);
    template<class Fields>
    void trade_row(std::int64_t n, const pf_trade_t& trade, std::uint64_t entry_incarnation,
                   std::int64_t close_cause, Fields fields);
    [[noreturn]] void io_error(const char* operation, int number) {
        fail();
        throw WriterError(WriterFailure::io, std::string("report sink ") + operation + ": "
                          + std::error_code(number, std::generic_category()).message(), number);
    }

    void validate_stream() {
        struct stat info{};
        int result;
        do { result = ::fstat(descriptor, &info); } while (result < 0 && errno == EINTR);
        if (result < 0) io_error("fstat failed", errno);
        socket = S_ISSOCK(info.st_mode);
        if (!socket && !S_ISFIFO(info.st_mode))
            io_error("fd is not a FIFO or stream socket", EINVAL);
        if (socket) {
            int type = 0;
            socklen_t length = sizeof type;
            do { result = ::getsockopt(descriptor, SOL_SOCKET, SO_TYPE, &type, &length); }
            while (result < 0 && errno == EINTR);
            if (result < 0) io_error("getsockopt failed", errno);
            if (type != SOCK_STREAM) io_error("fd is not a stream socket", EINVAL);
        }
    }

    void wait_writable() {
        pollfd ready{descriptor, POLLOUT, 0};
        int result;
        do { result = ::poll(&ready, 1, -1); } while (result < 0 && errno == EINTR);
        if (result < 0) io_error("poll failed", errno);
        if (ready.revents & POLLNVAL) io_error("poll invalid fd", EBADF);
        if (ready.revents & (POLLERR | POLLHUP)) io_error("stream peer closed", EPIPE);
    }

    void uncached() {
        struct stat info{};
        if (::fstat(descriptor, &info) != 0) io_error("stat failed", errno);
        if (!S_ISREG(info.st_mode)) io_error("requires a disk-backed regular file", EINVAL);
#if defined(__linux__)
        struct statfs filesystem{};
        if (::fstatfs(descriptor, &filesystem) != 0) io_error("filesystem query failed", errno);
        if (detail::scratch_filesystem_is_memory(filesystem.f_type))
            io_error("requires disk backing, not tmpfs or ramfs", EINVAL);
        const int flags = ::fcntl(descriptor, F_GETFL);
        if (flags < 0 || ::fcntl(descriptor, F_SETFL, flags | O_DIRECT) < 0)
            io_error("uncached I/O setup failed", errno);
#elif defined(__APPLE__)
        if (::fcntl(descriptor, F_NOCACHE, 1) < 0) io_error("uncached I/O setup failed", errno);
#else
        io_error("uncached I/O is unavailable", ENOTSUP);
#endif
    }
    void flush() {
        if (!used) return;
        const auto aligned = (used + io_alignment - 1) & ~(io_alignment - 1);
        std::memset(buffer + used, 0, aligned - used);
        std::size_t written = 0;
        const auto extent = borrowed ? used : admit(aligned);
        while (written < extent) {
            const auto count = borrowed
                ? (socket
                    ? ::send(descriptor, buffer + written, extent - written, MSG_NOSIGNAL)
                    : ::write(descriptor, buffer + written, extent - written))
                : ::pwrite(descriptor, buffer + written, extent - written, offset + written);
            if (count < 0) {
                const int number = errno;
                if (number == EINTR) continue;
                if (number == EAGAIN || number == EWOULDBLOCK) {
                    wait_writable();
                    continue;
                }
                io_error("write failed", number);
            }
            if (count == 0) io_error("write made no progress", EIO);
            written += static_cast<std::size_t>(count);
        }
        if (borrowed) {
            used = 0;
            return;
        }
        if (::ftruncate(descriptor, offset + used) != 0) io_error("truncate failed", errno);
        // Direct I/O bypasses data cache; a returned pwrite has released the
        // window, so reuse needs no sync. No buffered fallback or eviction.
        unsynced = true;
        if (used == io_window) { offset += used; used = 0; }
        // Keep a partial window for an aligned rewrite on the next append;
        // padding never appears inside the logical stream.
    }
    // One fdatasync (fsync on other systems) makes every written window and the
    // file size durable; write_trailer and abandon call it before they return.
    void synchronize() {
        if (!unsynced) return;
        int status;
#if defined(__linux__)
        do { status = ::fdatasync(descriptor); } while (status < 0 && errno == EINTR);
#else
        do { status = ::fsync(descriptor); } while (status < 0 && errno == EINTR);
#endif
        if (status < 0) io_error("synchronize failed", errno);
        unsynced = false;
    }
    void line(bool hashed = true) {
        // Line::append reserves the LF, even at the line limit.
        scratch.bytes[scratch.used] = '\n';
        std::string_view bytes{scratch.bytes.data(), scratch.used + 1};
        while (!bytes.empty()) {
            const auto take = std::min(io_window - used, bytes.size());
            std::memcpy(buffer + used, bytes.data(), take);
            used += take;
            bytes.remove_prefix(take);
            if (used == io_window) {
                // Hash each window once, just before losing its bytes. A
                // trailer can fill a window whose prefix was already hashed.
                if (hashed) hash.update({buffer, used});
                flush();
            }
        }
    }
    std::array<std::int64_t, 7> counts() const {
        return {{trailer.count_e, trailer.count_t, trailer.count_o, trailer.count_v,
                 trailer.count_k, trailer.count_x, trailer.count_h}};
    }
    template<class Build>
    void record(char tag, std::int64_t& count, Build build) {
        try {
            require_writing();
            if (!enabled(tag, records)) invalid("report sink record is absent from the header");
            if (count == safe_integer) invalid("report sink record count exceeds its bound");
            scratch.clear(); build(scratch); line(); ++count;
        } catch (...) { fail(); throw; }
    }
};

LineWriter::LineWriter(const pf_report_sink_v1& sink) : state_(std::make_unique<State>(sink)) {}
LineWriter::LineWriter(const pf_report_sink_fd_v1& sink) : state_(std::make_unique<State>(sink)) {}
LineWriter::~LineWriter() { static_assert(sizeof(State) <= kWriterBytes); }

void LineWriter::begin_companion(std::string_view header_text) {
    auto& state = *state_;
    try {
        if (state.phase != State::Phase::configured || state.borrowed)
            throw WriterError(WriterFailure::invalid_state, "invalid companion writer state");
        state.scratch.clear();
        state.scratch.append(header_text);
        // Caller path follows symlinks (no O_NOFOLLOW). Same-file refusal
        // covers path primaries only; an fd primary may alias this target.
        int descriptor;
        do { descriptor = ::open(state.path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600); }
        while (descriptor < 0 && errno == EINTR);
        if (descriptor < 0) state.io_error("companion open failed", errno);
        state.descriptor = descriptor;
        state.uncached();
        state.phase = State::Phase::writing;
        state.line();
    } catch (...) { state.fail(); throw; }
}

void LineWriter::companion_record(std::string_view record_text) {
    auto& state = *state_;
    try {
        state.require_writing();
        state.scratch.clear();
        state.scratch.append(record_text);
        state.line();
    } catch (...) { state.fail(); throw; }
}

void LineWriter::finish_companion(std::string_view counts, std::string_view base_sha256) {
    auto& state = *state_;
    if (state.phase == State::Phase::complete) return;
    try {
        state.require_writing();
        state.hash.update({state.buffer, state.used});
        const auto digest = state.hash.hex_digest();
        auto& line = state.scratch;
        line.clear();
        line.append("{\"trailer\":\"pf-report-replay\",\"version\":1,\"counts\":");
        line.append(counts);
        line.append(",\"sha256\":"); wire_string(line, digest);
        if (!base_sha256.empty()) {
            line.append(",\"base_sha256\":"); wire_string(line, base_sha256);
        }
        line.append('}');
        state.line(false);
        state.flush();
        state.synchronize();
        state.phase = State::Phase::complete;
    } catch (...) { state.fail(); throw; }
}

void LineWriter::write_header(const RecordSet& records) {
    auto& state = *state_;
    try {
        if (state.phase != State::Phase::configured)
            throw WriterError(WriterFailure::invalid_state, "report sink header was already attempted");
        header(state.scratch, records);
        if (state.borrowed) {
            state.validate_stream();
        } else {
            int descriptor;
            do { descriptor = ::open(state.path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666); }
            while (descriptor < 0 && errno == EINTR);
            if (descriptor < 0) state.io_error("open failed", errno);
            state.descriptor = descriptor;
            state.uncached();
        }
        state.records = records;
        state.phase = State::Phase::writing;
        state.line();
    } catch (...) { state.fail(); throw; }
}

void LineWriter::write_e(const pf_equity_point_t& point) {
    auto& state = *state_;
    try {
        state.require_writing();
        if (state.trailer.count_e == safe_integer) invalid("report sink E count exceeds its bound");
        if (state.has_equity_time && point.time_ms < state.equity_time)
            invalid("report sink equity times are not ordered");
        auto& line = state.scratch;
        line.clear();
        line.append("[\"E\","); integer(line, point.time_ms);
        line.append(','); real(line, point.equity);
        line.append(','); real(line, point.open_profit);
        line.append(']'); state.line();
        if (state.trailer.count_e == 0) state.diagnostics.first = point;
        state.diagnostics.last = point;
        ++state.trailer.count_e;
        state.has_equity_time = true;
        state.equity_time = point.time_ms;
    } catch (...) { state.fail(); throw; }
}

void LineWriter::write_t(std::int64_t n, const pf_trade_t& trade,
                         std::uint64_t entry_incarnation, std::int64_t close_cause,
                         std::string_view entry_id, std::string_view exit_id,
                         std::string_view exit_comment) {
    state_->trade_row(n, trade, entry_incarnation, close_cause, [&](Line& line) {
        for (const auto value : {entry_id, exit_id, exit_comment}) {
            line.append(','); wire_string(line, value);
        }
    });
}

void LineWriter::write_trade_fields(std::int64_t n, const pf_trade_t& trade,
                                    std::uint64_t entry_incarnation, std::int64_t close_cause,
                                    const TradeFieldReader& fields) {
    state_->trade_row(n, trade, entry_incarnation, close_cause, [&](Line& line) {
        using Field = report::TradeTextV1;
        for (const auto field : {Field::EntryId, Field::ExitId, Field::ExitComment}) {
            line.append(','); wire_field(line, fields, field);
        }
    });
}

template<class Fields>
void LineWriter::State::trade_row(std::int64_t n, const pf_trade_t& trade,
                                  std::uint64_t entry_incarnation, std::int64_t close_cause,
                                  Fields fields) {
    auto& state = *this;
    try {
        state.require_writing();
        if (state.trailer.count_t == safe_integer || n != state.trailer.count_t + 1)
            invalid("report sink trade row numbers must start at one and be contiguous");
        auto& line = state.scratch;
        line.clear();
        line.append("[\"T\","); integer(line, n);
        line.append(trade.is_long ? ",\"long\"," : ",\"short\",");
        integer(line, trade.entry_time); line.append(','); integer(line, trade.exit_time);
        const double values[] = {trade.entry_price, trade.exit_price, trade.qty, trade.pnl,
                                 trade.pnl_pct, trade.max_runup, trade.max_drawdown, trade.commission};
        for (const double value : values) { line.append(','); real(line, value); }
        line.append(','); integer(line, trade.entry_bar_index);
        line.append(','); integer(line, trade.exit_bar_index);
        line.append(trade.open_at_end ? ",true," : ",false,");
        unsigned_integer(line, entry_incarnation); line.append(','); integer(line, close_cause);
        fields(line);
        line.append(','); real(line, trade.entry_commission);
        line.append(']'); state.line(); ++state.trailer.count_t;
        if (trade.entry_bar_index <= 0) state.diagnostics.trade_at_start = 1;
    } catch (...) { state.fail(); throw; }
}

pf_report_sink_diagnostics_v1 LineWriter::diagnostics() const noexcept {
    pf_report_sink_diagnostics_v1 result{};
    if (state_->phase == State::Phase::complete) {
        result = state_->diagnostics;
        result.count_e = state_->trailer.count_e;
        result.complete = 1;
    }
    result.struct_size = sizeof result;
    result.version = 1;
    return result;
}

void LineWriter::release() noexcept {
    auto& state = *state_;
    state.fail();
    if (!state.borrowed && state.descriptor >= 0) {
        state.counted.reset();
        ::close(std::exchange(state.descriptor, -1));
    }
}

void LineWriter::abandon() {
    auto& state = *state_;
    try {
        state.require_writing();
        // line() can cross the fixed buffer boundary. Flush its retained
        // suffix here so EOF follows LF, never a partially emitted record.
        state.flush();
        state.synchronize();
        state.fail();
    } catch (...) {
        state.fail();
        throw;
    }
}

Trailer LineWriter::write_trailer() {
    auto& state = *state_;
    if (state.phase == State::Phase::complete) return state.trailer;
    off_t record_end = -1;
    try {
        state.require_writing();
        // A stream flush releases the tail; a file flush retains it for
        // aligned rewrite. Consume exactly the logical bytes before either.
        state.hash.update({state.buffer, state.used});
        state.flush();
        const auto digest = state.hash.hex_digest();
        auto& line = state.scratch;
        line.clear();
        line.append("{\"trailer\":\"pf-report-sink\",\"version\":1,\"counts\":{");
        const auto counts = state.counts();
        bool first = true;
        for (std::size_t i = 0; i < tags.size(); ++i) {
            if (!enabled(tags[i], state.records)) continue;
            if (!first) line.append(',');
            first = false;
            line.append('"'); line.append(tags[i]); line.append("\":"); integer(line, counts[i]);
        }
        line.append("},\"sha256\":\""); line.append(digest); line.append("\"}");
        if (!state.borrowed) record_end = state.offset + static_cast<off_t>(state.used);
        state.line(false); state.flush(); state.synchronize();
        std::memcpy(state.trailer.sha256_hex, digest.c_str(), digest.size() + 1);
        state.phase = State::Phase::complete;
        return state.trailer;
    } catch (...) {
        // The trailer may already be readable even though sync failed.
        // Restore the whole-record prefix without masking the original error.
        if (record_end >= 0) {
            int status;
            do { status = ::ftruncate(state.descriptor, record_end); }
            while (status < 0 && errno == EINTR);
        }
        state.fail();
        throw;
    }
}

void LineWriter::write_o(std::int64_t row, std::int64_t open_ms, std::int64_t close_ms,
                         const double* values, std::int64_t count) {
    ValueAt read;
    if (values) read = [values](std::size_t i) { return values[i]; };
    write_o_from(row,open_ms,close_ms,read,count);
}

void LineWriter::write_o_from(std::int64_t row, std::int64_t open_ms, std::int64_t close_ms,
                              const ValueAt& values, std::int64_t count) {
    auto& state = *state_;
    state.record('O', state.trailer.count_o, [&](Line& line) {
        if (row != state.trailer.count_o)
            invalid("report sink output rows must start at zero and be contiguous");
        line.append("[\"O\","); integer(line, row);
        line.append(','); nullable_time(line, open_ms);
        line.append(','); nullable_time(line, close_ms);
        append_values(line, values, count, state.records.series_slots);
    });
}

void LineWriter::write_v(const pf_output_event_v1_t& event, std::string_view message) {
    auto& state = *state_;
    state.record('V', state.trailer.count_v, [&](Line& line) {
        line.append("[\"V\","); unsigned_integer(line, event.sequence);
        line.append(','); integer(line, event.output_index);
        line.append(','); integer(line, event.bar_index);
        line.append(','); nullable_time(line, event.bar_open_ms);
        line.append(','); nullable_time(line, event.bar_close_ms);
        line.append(','); integer(line, event.ordinal_in_bar);
        line.append(','); integer(line, event.phase);
        line.append(','); integer(line, event.confirmed);
        line.append(','); real(line, event.value);
        line.append(','); hash64(line, event.message_hash64);
        line.append(',');
        if (event.message) wire_string(line, message);
        else line.append("null");
        line.append(']');
    });
}

void LineWriter::write_k(const double* values, std::int64_t count) {
    ValueAt read;
    if (values) read = [values](std::size_t i) { return values[i]; };
    write_k_from(read,count);
}

void LineWriter::write_k_from(const ValueAt& values, std::int64_t count) {
    auto& state = *state_;
    state.record('K', state.trailer.count_k, [&](Line& line) {
        if (state.trailer.count_k != 0) invalid("report sink constants were already written");
        line.append("[\"K\"");
        append_values(line, values, count, state.records.constant_count);
    });
}

void LineWriter::write_x(const pf_trace_entry_t& entry, std::string_view name) {
    auto& state = *state_;
    state.record('X', state.trailer.count_x, [&](Line& line) {
        line.append("[\"X\","); integer(line, entry.timestamp);
        line.append(','); integer(line, entry.bar_index);
        line.append(','); wire_string(line, name);
        line.append(','); real(line, entry.value);
        line.append(']');
    });
}

void LineWriter::write_h(std::uint64_t hash) {
    auto& state = *state_;
    state.record('H', state.trailer.count_h, [&](Line& line) {
        line.append("[\"H\","); hash64(line, hash); line.append(']');
    });
}

// The file counts with the other work files of the run. A stream never comes here.
// One window is always smaller than what may go in one piece.
std::size_t LineWriter::State::admit(std::size_t bytes) {
    if (!counted) {
        auto files = detail::ScratchFile::work_files();
        if (!files) return bytes;
        counted = std::make_unique<detail::WorkFiles::File>(std::move(files));
        counted->opened(descriptor);
    }
    try {
        return counted->admit(static_cast<std::uint64_t>(offset), bytes, detail::QuotaArtifact::sink);
    } catch (const coded<std::runtime_error>& error) {
        // Every caller handles the writer's own error type. Keep the code and its values.
        WriterError refused(WriterFailure::io, error.what());
        static_cast<RunFailureInfo&>(refused) = error;
        throw refused;
    }
}

// The way back: the lines from above as the rows of a report in JSON.
namespace {

static_assert(sizeof(void*) != 8 || sizeof(pf_report_rows_v1) == 96);

constexpr std::size_t wide = 32; // no number and no name with its signs is longer

// The text in front of a value: {"time_ms": before the first one, ,"equity": before the next.
struct RowKey {
    std::array<char, wide> text{};
    std::size_t size = 0;
    void name(std::string_view field, bool first) {
        text[0] = first ? '{' : ',';
        text[1] = '"';
        std::copy(field.begin(), field.end(), text.begin() + 2);
        text[field.size() + 2] = '"';
        text[field.size() + 3] = ':';
        size = field.size() + 4;
    }
};

// The place for the rows of one kind.
struct RowText {
    char *const begin, *const end;
    char* at;
    std::uint64_t rows = 0;
    RowText(char* place, std::uint64_t room) : begin(place), end(place + room), at(place) {}
};

// Copies up to 32 bytes, in one step where so many can be read.
char* put(char* to, const char* from, std::size_t size, const char* end) noexcept {
    if (static_cast<std::size_t>(end - from) >= wide) std::memcpy(to, from, wide);
    else std::memcpy(to, from, size);
    return to + size;
}

// Of a line of one kind a report shows the first Front values and the last one.
template<std::size_t Front, std::size_t Columns>
class RowKind {
    std::array<RowKey, Front + 1> keys_;
    std::size_t room_ = wide + 2; // for the longest row
public:
    explicit RowKind(const Column (&line)[Columns]) {
        for (std::size_t i = 0; i <= Front; ++i) {
            keys_[i].name(line[i < Front ? i : Columns - 1].field, i == 0);
            room_ += keys_[i].size + wide;
        }
    }
    // at stands behind the tag's comma, stop on the line end.
    int take(const char* at, const char* stop, const char* end, RowText& rows) const noexcept {
        if (static_cast<std::size_t>(rows.end - rows.at) < room_) return PF_REPORT_ROWS_NO_ROOM;
        char* to = rows.at;
        const auto value = [&](const RowKey& key, const char* next) {
            const auto size = static_cast<std::size_t>(next - at);
            if (size - 1 >= wide) return false;
            std::memcpy(to, key.text.data(), wide);
            to = put(to + key.size, at, size, end);
            return true;
        };
        for (std::size_t i = 0; i < Front; ++i) {
            const auto* next = static_cast<const char*>(std::memchr(at, ',', static_cast<std::size_t>(stop - at)));
            if (!next || !value(keys_[i], next)) return PF_REPORT_ROWS_OTHER_LINE;
            at = next + 1;
        }
        if constexpr (Front + 1 < Columns) {
            // Texts of the script stand between, but none behind the last comma.
            const char* last = stop;
            while (last[-1] != ',') --last;
            at = last;
        }
        if (stop[-1] != ']' || !value(keys_[Front], stop - 1)) return PF_REPORT_ROWS_OTHER_LINE;
        *to++ = '}';
        *to++ = ',';
        rows.at = to;
        ++rows.rows;
        return PF_REPORT_ROWS_TAKEN;
    }
};

// A report says "missing" for a value that isn't finite, but it can't do so for a quantity.
bool has_quantity(const char* at, const char* stop) noexcept {
    static_assert(trade_columns[6].field == std::string_view("qty"));
    for (int i = 0; i < 6; ++i) {
        at = static_cast<const char*>(std::memchr(at, ',', static_cast<std::size_t>(stop - at)));
        if (!at) return false;
        ++at;
    }
    return *at != 'n';
}

} // namespace

int take_rows(pf_report_rows_v1& piece) noexcept {
    piece.text_used = piece.equity_size = piece.equity_rows = piece.trades_size = piece.trades_rows = 0;
    if ((piece.text_size && !piece.text) || (piece.equity_room && !piece.equity)
        || (piece.trades_room && !piece.trades))
        return PF_REPORT_ROWS_INVALID;
    const RowKind<2, std::size(equity_columns)> equity_kind(equity_columns);
    const RowKind<16, std::size(trade_columns)> trade_kind(trade_columns);
    RowText equity(piece.equity, piece.equity_room), trades(piece.trades, piece.trades_room);
    const char* at = piece.text;
    const char* const end = at + piece.text_size;
    int result = PF_REPORT_ROWS_TAKEN;
    while (at != end) {
        const auto* stop = static_cast<const char*>(std::memchr(at, '\n', static_cast<std::size_t>(end - at)));
        if (!stop) break;
        result = PF_REPORT_ROWS_OTHER_LINE;
        if (stop - at > 5 && at[0] == '[' && at[1] == '"' && at[3] == '"' && at[4] == ',') {
            if (at[2] == 'E') result = equity_kind.take(at + 5, stop, end, equity);
            else if (at[2] == 'T' && has_quantity(at + 5, stop)) result = trade_kind.take(at + 5, stop, end, trades);
        }
        if (result != PF_REPORT_ROWS_TAKEN) break;
        at = stop + 1;
    }
    piece.text_used = static_cast<std::uint64_t>(at - piece.text);
    piece.equity_size = static_cast<std::uint64_t>(equity.at - equity.begin);
    piece.equity_rows = equity.rows;
    piece.trades_size = static_cast<std::uint64_t>(trades.at - trades.begin);
    piece.trades_rows = trades.rows;
    return result;
}

} // namespace report_sink
} // namespace pineforge
