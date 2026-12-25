// SPDX-License-Identifier: Apache-2.0
// Link observer for the real CLI, independent of runner work accounting.
// GNU --wrap observes references from both static support libraries and main;
// SQLite itself can be static or shared. No query/result/metric is substituted.
#include <pineforge/pineforge.h>
#include <sqlite3.h>

#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

namespace {
struct Observer {
    std::mutex mutex;
    std::map<sqlite3_stmt*, unsigned long long> rows;
    FILE* output = nullptr;
    // Replay runs on the opening thread. Delivery polls on another thread.
    const std::thread::id owner = std::this_thread::get_id();
    unsigned long long prepared = 0, asked = 0, batch_steps = 0;
    Observer() {
        if (const auto* path = std::getenv("PINEFORGE_LEDGER_WORK_LOG"))
            output = std::fopen(path, "a");
        if (output) {
            std::fprintf(output, "{\"type\":\"linkage\",\"sqlite_version\":\"%s\"}\n", sqlite3_libversion());
            std::fflush(output);
        }
    }
    ~Observer() {
        if (!output) return;
        std::fprintf(output, "{\"type\":\"questions\",\"prepared\":%llu,\"asked\":%llu,\"batch_steps\":%llu}\n",
                     prepared, asked, batch_steps);
        std::fclose(output);
    }
};
Observer& observer() { static Observer value; return value; }

// On replay, the state read follows the actions and the clear follows the
// report check. Keep just the conversions in that interval, on this thread.
thread_local std::vector<std::uint64_t> numbers;
thread_local bool reading_report = false;
void converted(double number) {
    if (!reading_report) return;
    std::uint64_t bits;
    std::memcpy(&bits, &number, sizeof bits);
    numbers.push_back(bits);
}

decltype(&strategy_stream_state_hash) read_hash;
decltype(&strategy_stream_order_actions_clear) clear_actions;
std::uint64_t observed_hash(pf_strategy_t state) {
    const auto hash = read_hash(state);
    auto& value = observer();
    std::lock_guard<std::mutex> lock(value.mutex);
    std::fprintf(value.output, "{\"type\":\"state_hash\",\"value\":\"%llu\"}\n",
                 static_cast<unsigned long long>(hash));
    numbers.clear();
    reading_report = true;
    return hash;
}
void observed_clear(pf_strategy_t state) {
    if (reading_report) {
        auto& value = observer();
        std::lock_guard<std::mutex> lock(value.mutex);
        std::fputs("{\"type\":\"report_numbers\",\"bits\":[", value.output);
        bool first = true;
        for (auto bits : numbers) {
            std::fprintf(value.output, "%s%llu", first ? "" : ",", static_cast<unsigned long long>(bits));
            first = false;
        }
        std::fputs("]}\n", value.output);
        reading_report = false;
    }
    clear_actions(state);
}
}

extern "C" void* __real_dlsym(void*, const char*);
extern "C" void* __wrap_dlsym(void* library, const char* name) {
    auto* address = __real_dlsym(library, name);
    if (!address || !observer().output) return address;
    if (std::strcmp(name, "strategy_stream_state_hash") == 0) {
        read_hash = reinterpret_cast<decltype(read_hash)>(address);
        return reinterpret_cast<void*>(&observed_hash);
    }
    if (std::strcmp(name, "strategy_stream_order_actions_clear") == 0) {
        clear_actions = reinterpret_cast<decltype(clear_actions)>(address);
        return reinterpret_cast<void*>(&observed_clear);
    }
    return address;
}

// Count both ways libstdc++ inserts a double (the operator can be inlined)
// and the general-precision to_chars overload. Always run the real writer.
extern "C" std::ostream& __real__ZNSolsEd(std::ostream&, double);
extern "C" std::ostream& __wrap__ZNSolsEd(std::ostream& out, double x) {
    converted(x);
    return __real__ZNSolsEd(out, x);
}
extern "C" std::ostream& __real__ZNSo9_M_insertIdEERSoT_(std::ostream&, double);
extern "C" std::ostream& __wrap__ZNSo9_M_insertIdEERSoT_(std::ostream& out, double x) {
    converted(x);
    return __real__ZNSo9_M_insertIdEERSoT_(out, x);
}
extern "C" std::to_chars_result __real__ZSt8to_charsPcS_dSt12chars_formati(
    char*, char*, double, std::chars_format, int);
extern "C" std::to_chars_result __wrap__ZSt8to_charsPcS_dSt12chars_formati(
    char* first, char* last, double x, std::chars_format fmt, int precision) {
    if (fmt == std::chars_format::general && precision == 17) converted(x);
    return __real__ZSt8to_charsPcS_dSt12chars_formati(first, last, x, fmt, precision);
}

// Give the two writers the same timestamps and free space for the byte
// comparison. Keep deadlines on background threads on the real clock.
namespace {
using namespace std::chrono;
namespace fs = std::filesystem;
const auto opening_thread = std::this_thread::get_id();
const bool fixed_samples = std::getenv("PINEFORGE_LEDGER_FIXED_SAMPLES") != nullptr;
}
extern "C" system_clock::time_point real_wall() asm("__real__ZNSt6chrono3_V212system_clock3nowEv");
extern "C" steady_clock::time_point real_steady() asm("__real__ZNSt6chrono3_V212steady_clock3nowEv");
extern "C" fs::space_info real_space(const fs::path&, std::error_code&)
    asm("__real__ZNSt10filesystem5spaceERKNS_7__cxx114pathERSt10error_code");
extern "C" system_clock::time_point __wrap__ZNSt6chrono3_V212system_clock3nowEv() {
    return fixed_samples ? system_clock::time_point(seconds(1704070800)) : real_wall();
}
extern "C" steady_clock::time_point __wrap__ZNSt6chrono3_V212steady_clock3nowEv() {
    if (!fixed_samples || std::this_thread::get_id() != opening_thread) return real_steady();
    static const auto start = real_steady();
    return start;
}
extern "C" fs::space_info __wrap__ZNSt10filesystem5spaceERKNS_7__cxx114pathERSt10error_code(
        const fs::path& path, std::error_code& error) {
    auto space = real_space(path, error);
    if (fixed_samples && !error) space.available = 1ULL << 36;
    return space;
}

extern "C" int __real_sqlite3_step(sqlite3_stmt*);
extern "C" int __real_sqlite3_finalize(sqlite3_stmt*);
extern "C" int __real_sqlite3_prepare_v2(sqlite3*, const char*, int, sqlite3_stmt**, const char**);
extern "C" int __real_sqlite3_exec(sqlite3*, const char*, sqlite3_callback, void*, char**);

extern "C" int __wrap_sqlite3_prepare_v2(sqlite3* db, const char* sql, int size,
                                         sqlite3_stmt** statement, const char** tail) {
    auto& value = observer();
    if (value.output && std::this_thread::get_id() == value.owner) ++value.prepared;
    return __real_sqlite3_prepare_v2(db, sql, size, statement, tail);
}

extern "C" int __wrap_sqlite3_exec(sqlite3* db, const char* sql, sqlite3_callback callback,
                                   void* context, char** error) {
    // Count each direct batch once, and the steps that SQLite takes for all of
    // them. During replay these are single transaction commands. The schema
    // batches are fixed work at open.
    auto& value = observer();
    if (!value.output || std::this_thread::get_id() != value.owner)
        return __real_sqlite3_exec(db, sql, callback, context, error);
    ++value.prepared;
    ++value.asked;
    const auto count_step = [](void* steps) {
        ++*static_cast<unsigned long long*>(steps);
        return 0; // go on
    };
    sqlite3_progress_handler(db, 1, count_step, &value.batch_steps);
    const auto result = __real_sqlite3_exec(db, sql, callback, context, error);
    sqlite3_progress_handler(db, 0, nullptr, nullptr);
    return result;
}

extern "C" int __wrap_sqlite3_step(sqlite3_stmt* statement) {
    auto& value = observer();
    if (value.output && std::this_thread::get_id() == value.owner && !sqlite3_stmt_busy(statement))
        ++value.asked; // First step of each execution, regardless of result row count.
    const auto result = __real_sqlite3_step(statement);
    if (value.output && result == SQLITE_ROW) {
        std::lock_guard<std::mutex> lock(value.mutex);
        ++value.rows[statement];
    }
    return result;
}

extern "C" int __wrap_sqlite3_finalize(sqlite3_stmt* statement) {
    auto& value = observer();
    if (statement && value.output) {
        std::lock_guard<std::mutex> lock(value.mutex);
        const auto* sql = sqlite3_sql(statement);
        // Both old ordinal selection and the indexed replacement return this
        // seventh column; batch unsent selection and replay do not.
        const bool dispatch = sql && std::strstr(sql, "s.unsent") &&
            std::strstr(sql, "LIMIT 1") && sqlite3_column_count(statement) == 7;
        std::fprintf(value.output,
            "{\"type\":\"%s\",\"rows\":%llu,\"vm_steps\":%d,\"fullscan_steps\":%d}\n",
            dispatch ? "dispatch" : "sqlite", value.rows[statement],
            sqlite3_stmt_status(statement, SQLITE_STMTSTATUS_VM_STEP, 0),
            sqlite3_stmt_status(statement, SQLITE_STMTSTATUS_FULLSCAN_STEP, 0));
        value.rows.erase(statement);
        std::fflush(value.output);
    }
    return __real_sqlite3_finalize(statement);
}

// Linux x86-64, libstdc++'s C++11 string ABI; the lab builds this observer.
// The entry is the existing eight-argument array metric routine, not the
// producer's staging counter. n is the actual whole-curve pass population.
#define PF_RATIO_SYMBOL \
    "_ZN9pineforge7metrics20compute_equity_statsEPK17pf_equity_point_sldRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEddld"
extern "C" pf_equity_stats_t real_ratios(const pf_equity_point_t*, std::int64_t,
    double, const std::string&, double, double, std::int64_t, double)
    asm("__real_" PF_RATIO_SYMBOL);
extern "C" pf_equity_stats_t observed_ratios(const pf_equity_point_t*, std::int64_t,
    double, const std::string&, double, double, std::int64_t, double)
    asm("__wrap_" PF_RATIO_SYMBOL);

extern "C" pf_equity_stats_t observed_ratios(const pf_equity_point_t* points,
    std::int64_t count, double capital, const std::string& timezone,
    double first, double last, std::int64_t market, double net) {
    auto& value = observer();
    if (value.output) {
        std::lock_guard<std::mutex> lock(value.mutex);
        std::fprintf(value.output, "{\"type\":\"ratio\",\"points\":%lld}\n",
                     static_cast<long long>(count));
        std::fflush(value.output);
    }
    return real_ratios(points, count, capital, timezone, first, last, market, net);
}
