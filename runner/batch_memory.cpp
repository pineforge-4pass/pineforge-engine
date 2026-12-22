// SPDX-License-Identifier: Apache-2.0
#include "batch_memory.hpp"
#include <cinttypes>
#include <filesystem>
#include <fstream>
#include <new>
#include <sys/resource.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace pineforge::batch {
namespace {
namespace fs = std::filesystem;
constexpr std::uint64_t kib = 1024, mib = 1024 * kib;
// The usual stack of a main thread. A script can recurse as deep as before.
constexpr std::uint64_t stack_bytes = 8 * mib;
// Kept back from the run, so that a failure can still be written.
constexpr std::uint64_t reserve = 512 * kib;

std::uint64_t sum(std::initializer_list<std::uint64_t> parts) {
    std::uint64_t total = 0;
    for (const auto n : parts) total = n > UINT64_MAX - total ? UINT64_MAX : total + n;
    return total;
}
std::uint64_t size_of(const string& path) {
    std::error_code error;
    const std::uint64_t size = path.empty() ? 0 : fs::file_size(path, error);
    return error ? 0 : size;
}

// The mappings of this process now. The system counts writable private memory
// as data. Every other readable mapping counts whole, also where no page of it
// is resident yet. The stack is left out: it has a limit of its own.
struct Mapped { std::uint64_t data = 0, other = 0; };
Mapped mapped() {
    std::ifstream maps("/proc/self/maps");
    if (!maps) throw Unsupported("counting memory without /proc/self/maps");
    Mapped result;
    for (string line; std::getline(maps, line);) {
        std::uint64_t start = 0, end = 0;
        char rights[5]{};
        check(std::sscanf(line.c_str(), "%" SCNx64 "-%" SCNx64 " %4s", &start, &end, rights) == 3,
              "cannot read /proc/self/maps");
        constexpr string_view stack = "[stack]";
        if ((rights[0] != 'r' && rights[1] != 'w') ||
            (line.size() > stack.size() && string_view(line).substr(line.size()-stack.size()) == stack)) continue;
        (rights[1] == 'w' && rights[3] == 'p' ? result.data : result.other) += end - start;
    }
    return result;
}

// The buffer of read_file: pieces of 64 KiB, and twice the room when it is full.
std::uint64_t text_room(std::uint64_t bytes) {
    auto room = std::min(bytes, 64 * kib);
    while (room < bytes) room *= 2;
    return room;
}

struct BarFile {
    std::uint64_t bytes = 0, rows = 0, longest = 0; // longest: the longest line of a CSV file
    bool binary = false;
};
// Rows from the size, or from one pass over a CSV file in small pieces. A file
// that is not there counts nothing: the loader refuses it by name.
BarFile measure(const fs::path& path, bool binary) {
    std::error_code error;
    const auto status = fs::status(path, error);
    if (error) return {};
    if (!fs::is_regular_file(status))
        throw Failure("the memory of a run can only be counted for regular bar files: " + path.string(),
                      "run_request_invalid", object({{"option","arguments"}}));
    BarFile file{fs::file_size(path, error), 0, 0, binary};
    if (error) return {};
    if (binary) {
        file.rows = file.bytes / sizeof(pf_bar_t);
        return file;
    }
    std::ifstream in(path, std::ios::binary);
    std::array<char, 64 * kib> piece;
    std::uint64_t lines = 0, line = 0;
    while (in.read(piece.data(), piece.size()) || in.gcount())
        for (auto at = piece.data(), end = at + in.gcount(); at != end; ++at) {
            const bool ends = *at == '\n' || *at == '\r';
            lines += ends && line;
            line = ends ? 0 : line + 1;
            file.longest = std::max(file.longest, line);
        }
    lines += line != 0;
    file.rows = lines ? lines - 1 : 0; // the first line names the columns
    return file;
}

// What loading a CSV file takes beyond its rows: one piece of the text. A long
// line needs a longer piece, held twice while it grows, and a cell in quotes is
// copied.
std::uint64_t reading(const BarFile& file) { return file.binary ? 0 : mib + 8 * file.longest; }

// One recorded row when the report is put together. It is held as parsed
// values, as the document made from them and as the text of that document.
std::uint64_t recorded_row(std::uint64_t series) {
    constexpr std::uint64_t value = sizeof(Value), name = sizeof(string);
    // A long number has its digits in a block outside the value; a time has not.
    constexpr std::uint64_t digits = 48, block = 16;
    const auto parsed = (3 + series) * (value + name) + series * digits + 2 * block + 2 * value;
    // Both times are in lists with twice the room and in their copy. The last
    // series is in such a list and in two copies, the ones before it in one.
    const auto document = 6 * value + (series + 1) * (value + digits) + 2 * value + digits;
    // The text is in a buffer with twice the room and in the report.
    const auto text = 3 * (2 * 16 + series * 25);
    return parsed + document + text;
}

// A byte of JSON text takes up to 16 bytes as values, and a report holds the
// values of its settings and feed lists in up to eight places.
constexpr std::uint64_t json_copies = 16 * 8;

void lower(int resource, std::uint64_t bytes) {
    struct rlimit limit{};
    check(!::getrlimit(resource, &limit), "cannot read a limit of the system");
    limit.rlim_cur = std::min<std::uint64_t>(limit.rlim_cur, bytes);
    check(!::setrlimit(resource, &limit), "cannot set a limit of the system");
}

// An allocation that fails in code that may not throw reaches no handler. Its
// document is made while there is memory and written from here.
struct LastWord {
    int output = -1;
    string line;
    std::terminate_handler next = nullptr;
} last_word;
void write_last_word() {
    try {
        if (const auto error = std::current_exception()) std::rethrow_exception(error);
    } catch (const std::bad_alloc&) {
        try { write_all(last_word.output, last_word.line); } catch (...) {}
        ::_exit(1);
    } catch (...) {}
    last_word.next();
}
} // namespace

ProcessMemory::ProcessMemory(const Options& o, const Inputs& in)
    : limit_(o.process_limit), store_limit_(o.memory_limit), recorded_(o.outputs) {
    struct rlimit stack{};
    check(!::getrlimit(RLIMIT_STACK, &stack), "cannot read the stack limit");
    stack_ = std::min<std::uint64_t>(stack.rlim_cur, stack_bytes);
    const auto now = mapped();
    // Whole steps: the length of an argument does not move the number.
    program_ = (now.data + now.other + stack_ + mib - 1) / mib * mib;

    constexpr std::uint64_t row = sizeof(pf_bar_t), close = sizeof(int64_t);
    std::uint64_t files = 0;
    const auto count = [&](const fs::path& path, bool binary, std::uint64_t kept, std::uint64_t copied) {
        const auto file = measure(path, binary);
        ++files;
        bars_ += file.rows * (kept + copied);
        reading_ = std::max(reading_, reading(file)); // one file after the other
        return file.rows;
    };
    const auto feeds = [&](const Value& table, std::uint64_t copied) {
        for (const auto& name : table.items) {
            if (name.kind != Value::Kind::String || name.value.empty()) continue; // the loader refuses it
            const auto path = fs::path(o.index).parent_path() / name.value;
            count(path, path.extension() == ".bin", row + close, copied);
        }
    };
    chart_rows_ = count(o.chart, o.binary, row, 0);
    // Every feed of the index is loaded, also one the script never asks for.
    for (const auto& symbol : in.index.get("symbols").items) feeds(symbol.get("feeds"), 0);
    // The engine keeps a copy of the chart's own feeds and of the auxiliary feed.
    feeds(in.index.get("own_feeds"), row);
    if (!o.aux_feed.empty()) count(o.aux_feed, false, row, row);

    // The tables every report has; for each file its record and the rest of the
    // pages its rows end in; the generated source, which the fingerprint reads.
    const auto page = static_cast<std::uint64_t>(::getpagesize());
    report_ = mib + files * (16 * kib + 4 * page) + text_room(size_of(o.cpp)) * 3 / 2
        + json_copies * (size_of(o.index) + size_of(o.info) + o.inputs.dump().size() + o.overrides.dump().size());
}

void ProcessMemory::add(const EngineMemory& engine) {
    const auto text = std::max(text_, engine.text);
    report_ += json_copies * (text - text_);
    text_ = text;
    if (recorded_) outputs_ = chart_rows_ * recorded_row(engine.series);
    if (!engine.plan) return;
    const auto& p = *engine.plan;
    if (!plan_) stores_ = p.store_bytes;
    engine_ = std::max(engine_, sum({p.fixed_bytes, p.feed_bytes, p.request_bytes,
                                     p.position_bytes, p.order_bytes, p.script_bytes, p.list_bytes}));
    smallest_stores_ = std::max(smallest_stores_, p.store_minimum_bytes);
    plan_ = p;
}

std::uint64_t ProcessMemory::counted() const {
    return sum({program_, bars_, reading_, engine_, outputs_, report_});
}
// What the allocator needs on top of the blocks it hands out.
std::uint64_t ProcessMemory::spare() const { return 2 * mib + counted() / 50; }
std::uint64_t ProcessMemory::others() const { return sum({counted(), spare()}); }
std::uint64_t ProcessMemory::minimum() const { return sum({others(), smallest_stores_}); }

std::optional<std::uint64_t> ProcessMemory::smallest_stores() const {
    if (!plan_) return std::nullopt;
    return smallest_stores_;
}
std::uint64_t ProcessMemory::stores() const {
    if (!limit_) return stores_;
    const auto left = *limit_ > others() ? *limit_ - others() : 0;
    return std::min(left, store_limit_.value_or(left));
}

Value ProcessMemory::document() const {
    // Without the engine's part there is no sum either.
    const auto known = [&](std::uint64_t n) { return plan_ ? Value(n) : Value{}; };
    auto doc = object({{"program",program_},{"bars",bars_},{"reading",reading_},{"engine",known(engine_)},
        {"outputs",outputs_},{"report",report_},{"spare",spare()},{"stores",known(stores())},
        {"minimum_bytes",known(minimum())},{"total_bytes",known(sum({others(), stores()}))},
        {"limit_bytes",limit_ ? Value(*limit_) : Value{}}});
    if (plan_)
        doc["engine_parts"] = object({{"fixed",plan_->fixed_bytes},{"feeds",plan_->feed_bytes},
            {"requests",plan_->request_bytes},{"position",plan_->position_bytes},{"orders",plan_->order_bytes},
            {"script",plan_->script_bytes},{"lists",plan_->list_bytes},
            {"smallest_stores",plan_->store_minimum_bytes},
            {"open_places",plan_->open_places}});
    return doc;
}
string ProcessMemory::parts(std::uint64_t stores) const {
    const std::pair<const char*, std::uint64_t> list[] = {{"program",program_},{"bars",bars_},
        {"reading",reading_},{"engine",engine_},{"outputs",outputs_},{"report",report_},{"spare",spare()},
        {"stores",stores}};
    string text;
    for (const auto& [name, bytes] : list)
        text += (text.empty() ? "" : ", ") + string(name) + " " + std::to_string(bytes);
    return text;
}

void ProcessMemory::admit() const {
    if (*limit_ >= minimum()) return;
    const auto smallest = std::to_string(minimum());
    throw Failure("the process memory limit of " + std::to_string(*limit_) + " bytes is below the " + smallest +
                  " bytes that this run needs: " + parts(smallest_stores_), "setting_rejected",
                  object({{"input","process_memory_limit"},{"reason","value_below_minimum"},{"minimum_bytes",smallest}}));
}

void ProcessMemory::hold(int output) {
    lower(RLIMIT_STACK, stack_);
    // The system counts data only, so everything else is taken off first. It
    // reads a limit of 0 as no limit.
    const auto fixed = sum({mapped().other, stack_, reserve});
    lower(RLIMIT_DATA, *limit_ > fixed ? *limit_ - fixed : 1);
    last_word.line = object({{"engine","pineforge"},{"error",exhausted()},
                             {"code","out_of_memory"},{"args",object()}}).dump() + "\n";
    if (std::exchange(held_, true)) return;
    last_word.output = output;
    last_word.next = std::set_terminate(write_last_word);
}
string ProcessMemory::exhausted() const {
    return "the run needed more memory than its process memory limit of " + std::to_string(*limit_) +
        " bytes, which was divided into " + parts(stores());
}
Failure ProcessMemory::failure() const {
    struct rlimit data{};
    if (!::getrlimit(RLIMIT_DATA, &data)) {
        data.rlim_cur = std::min<std::uint64_t>(data.rlim_max, data.rlim_cur + reserve);
        ::setrlimit(RLIMIT_DATA, &data);
    }
    return Failure(exhausted(), "out_of_memory");
}

void steady_allocator() {
#ifdef __GLIBC__
    ::mallopt(M_ARENA_MAX, 1);
    ::mallopt(M_MMAP_THRESHOLD, 128 * 1024);
    ::mallopt(M_TRIM_THRESHOLD, 128 * 1024);
#endif
}

string file_sha(const string& path) {
    std::ifstream in(path, std::ios::binary);
    check(in.good(), "cannot read " + path);
    Sha256 hash;
    std::array<char, 64 * kib> piece;
    while (in.read(piece.data(), piece.size()) || in.gcount())
        hash.update({piece.data(), static_cast<std::size_t>(in.gcount())});
    check(in.eof() && !in.bad(), "read failed: " + path);
    return hash.hex_digest();
}
} // namespace pineforge::batch
