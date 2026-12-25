// The first live report after a warm-up carries every trade the warm-up closed
// and every equity point and state hash it recorded. The runner takes those rows
// one at a time: ten times the trades or the bars must not hold more memory, and
// the bytes are those of the form that returns the rows as lists.
// held() counts live bytes requested through new. SQLite asks malloc, so
// held_by_sqlite() asks the database for what it holds itself.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include "../src/live_report.hpp"
#include "../src/native_execution_consumer.hpp"
#include "../runner/report.hpp"
#include "../runner/store.hpp"
#include "native_report_truth_fixture.hpp"
#include <pineforge/cache_policy.hpp>

#include <sqlite3.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unistd.h>

namespace {
using namespace pineforge;
using namespace pineforge::live;
using namespace r4_test;
namespace heap = global_allocation;

constexpr int round_trips = 50;
constexpr int warmup_bars = 2 * round_trips + 2;
constexpr std::size_t open_lots = 3;
// Room for the fixed buffers. The rows themselves need several times as much,
// which the list form shows on the same runs.
constexpr std::size_t allowance = 1 << 20;

// Closes round_trips * lots trades on its first bars, then holds open_lots lots
// at the end of the warm-up and sells them on the next bar. The number of bars is
// even; it alone decides how many equity points and state hashes there are.
// `row_bytes`, when it is given, is the room for report rows on the heap. Rows
// that need more go to a mapped file, which held() does not see. Under a report of
// its own marks the host marks a point in every calculation.
struct Warmed final : Host {
    const int bar_count;
    explicit Warmed(int lots, int bars_in_warmup = warmup_bars, std::size_t row_bytes = 0,
                    NativeReportPolicy report = NativeReportPolicy::KernelRecorded)
        : bar_count(bars_in_warmup) {
        const bool marks = report == NativeReportPolicy::KernelRecordedAtHostMarks;
        if (row_bytes) {
            CacheDefaults policy;
            policy.output_cache_bytes = row_bytes;
            set_cache_policy(policy);
        }
        auto config = l2_fixture::report_spec("live-first-read");
        config.report_policy = report;
        config.initial_capital = 1e9;
        calculation = [lots, marks, last = bar_count - 2](Host& host) {
            const int i = host.calculations - 1;
            if (marks) CHECK(host.mark_native_report_point(T + i * 60000));
            const bool held = host.physical_position().signed_units != 0.0;
            if (i > last || i % 2) {
                if (held) put(host, flat());
                return;
            }
            const int orders = i == last ? static_cast<int>(open_lots) : i < 2 * round_trips ? lots : 0;
            for (int n = 0; n < orders; ++n) put(host, tx(1));
        };
        REQUIRE(configure_native(config).status == NativeSetupStatus::Applied);
        set_broker_state_hash_recording(!marks);
        const auto bars = l2_fixture::feed(bar_count);
        REQUIRE(stream_begin(bars.data(), bar_count, "1", "1"));
        mark();
        REQUIRE(rows().size() == static_cast<std::size_t>(round_trips * lots));
        REQUIRE(range_end_trades_.size() == open_lots);
    }
    // The open lots as the report's last rows, through the production builder.
    void mark() {
        range_end_trades_.clear();
        if (position_side_ == PositionSide::FLAT) return;
        NativeExecutionConsumer::bound(*this).append_open_position_report_rows(
            *this, bar_fill_price(current_bar_.close),
            last_equity_point() ? last_equity_point()->time_ms : current_bar_.timestamp,
            bar_index_, active_account_currency_fx());
    }
    void next_input() {
        REQUIRE(stream_push_bar(l2_fixture::feed(bar_count + 1).back()));
        mark();
    }
    // True for a host whose presenter needs the whole report: every read then
    // takes its rows from there instead of the engine's own stores.
    bool whole_report = false;
    bool report_presenter_supports_non_full() const noexcept override { return !whole_report; }
    // Changes every row by itself, as a converted strategy shifts its bar numbers,
    // so a row that is presented twice or not at all shows in the bytes.
    void present_report(ReportC* out) const override {
        for (int i = 0; i < out->trades_len; ++i) {
            --out->trades[i].entry_bar_index;
            --out->trades[i].exit_bar_index;
        }
    }
};

struct Directory {
    std::string path;
    Directory() : path((std::filesystem::temp_directory_path()
                        / "pineforge-first-read-XXXXXX").string()) {
        REQUIRE(::mkdtemp(path.data()) != nullptr);
    }
    ~Directory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

constexpr const char* deployment = "first-read";

struct Reader {
    LiveReportAccumulator accumulator;
    ReportDeltas deltas;
    Reader(const std::string& directory, bool v2) : deltas(true, v2, {}, directory) {}

    // The rows one at a time, as the runner reads them.
    void begin(Host& host) {
        deltas.begin([&](const report::LiveReportVisitor& visitor) {
            return accumulator.visit_update(host, 0, visitor);
        }, deployment, [&] { return host.stream_state_hash(); });
    }
    // The rows as lists.
    std::string update(Host& host, std::uint64_t cursor) {
        const auto patch = accumulator.update(host, cursor);
        listed_rows = patch.trades.rows.size();
        listed_points = patch.equity.rows.size();
        listed_hashes = patch.hashes.rows.size();
        return deltas.update(patch, deployment, cursor, host.stream_state_hash());
    }
    std::size_t listed_rows = 0, listed_points = 0, listed_hashes = 0;
};

void same_bytes(int lots, bool v2, bool whole_report) {
    Directory directory;
    Warmed host(lots);
    host.whole_report = whole_report;
    Reader pieces(directory.path, v2), list(directory.path, v2);
    pieces.begin(host);
    CHECK(pieces.accumulator.work().fallback_report_reads == (whole_report ? 1u : 0u));
    const auto payload = list.update(host, 0);
    CHECK(list.listed_points >= static_cast<std::size_t>(warmup_bars));
    CHECK(list.listed_hashes >= static_cast<std::size_t>(warmup_bars));
    ReportStringSink text;
    pieces.deltas.write_first(text);
    CHECK(text.text == payload);
    CHECK(pieces.deltas.full_json() == list.deltas.full_json());
    CHECK(pieces.deltas.closed_trade_visits() == list.deltas.closed_trade_visits());
    // The next read starts at the last closed row, which both still hold.
    host.next_input();
    CHECK(pieces.update(host, 1) == list.update(host, 1));
    CHECK(pieces.deltas.full_json() == list.deltas.full_json());
}

// A host that marks its report itself is asked as well whether its presenter
// needs the whole report.
void at_own_marks(bool whole_report) {
    Directory directory;
    Warmed host(2, warmup_bars, 0, NativeReportPolicy::KernelRecordedAtHostMarks);
    host.whole_report = whole_report;
    Reader reader(directory.path, false);
    reader.begin(host);
    CHECK(reader.accumulator.work().fallback_report_reads == (whole_report ? 1u : 0u));
}

template<class Read>
std::size_t held(Read read) {
    struct Recording {
        Recording() { heap::recording = true; }
        ~Recording() { heap::recording = false; }
    };
    // Never reset the live count: a block of an earlier window may be freed in this one.
    const auto before = heap::peak_bytes = heap::live_bytes;
    {
        const Recording recording;
        read();
    }
    return heap::peak_bytes - before;
}

template<class Write>
std::size_t held_by_sqlite(Write write) {
    const auto before = sqlite3_memory_used();
    sqlite3_memory_highwater(1);
    write();
    return static_cast<std::size_t>(sqlite3_memory_highwater(0) - before);
}

std::uint64_t files_bytes(const std::string& ledger) {
    std::uint64_t bytes = 0;
    for (const char* suffix : {"", "-wal", "-shm"}) {
        std::error_code missing;
        const auto size = std::filesystem::file_size(ledger + suffix, missing);
        if (!missing) bytes += size;
    }
    return bytes;
}

// The first text that the ledger answers, empty when it has none.
std::string told(const std::string& ledger, const char* sql) {
    sqlite3* database = nullptr;
    sqlite3_stmt* row = nullptr;
    REQUIRE(sqlite3_open_v2(ledger.c_str(), &database, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_prepare_v2(database, sql, -1, &row, nullptr) == SQLITE_OK);
    std::string text;
    if (sqlite3_step(row) == SQLITE_ROW) text = reinterpret_cast<const char*>(sqlite3_column_text(row, 0));
    sqlite3_finalize(row);
    sqlite3_close(database);
    return text;
}

// Empty when the ledger holds no first report.
std::string stored_type(const std::string& ledger) {
    return told(ledger, "SELECT typeof(payload) FROM report_snapshots WHERE input_cursor=0");
}

// While it stands, each connection that is opened takes 2 MiB for one value at most. So the report of 10,000
// trades is too long for one, as that of a few million bars is for the 1,000,000,000 bytes that SQLite takes
// as it is usually built.
struct ShortValues {
    ShortValues() { REQUIRE(sqlite3_auto_extension(reinterpret_cast<void (*)()>(shorten)) == SQLITE_OK); }
    ~ShortValues() { sqlite3_reset_auto_extension(); }
    static int shorten(sqlite3* database, char**, const struct sqlite3_api_routines*) {
        sqlite3_limit(database, SQLITE_LIMIT_LENGTH, 2 * static_cast<int>(allowance));
        return SQLITE_OK;
    }
};

void rows_held() {
    constexpr int lots[] = {20, 200}; // 1,000 and 10,000 closed trades
    std::size_t in_pieces[2] = {}, as_list[2] = {};
    for (int run = 0; run < 2; ++run) {
        Directory directory;
        const auto streamed_path = directory.path + "/streamed.sqlite3";
        const auto text_path = directory.path + "/text.sqlite3";
        {
            Warmed host(lots[run]);
            Reader pieces(directory.path, false), list(directory.path, false);
            Ledger streamed(streamed_path, deployment), text(text_path, deployment);
            const ReportPayloadSource source = [&](ReportByteSink& sink) {
                pieces.deltas.write_first(sink);
            };
            in_pieces[run] = held([&] {
                pieces.begin(host);
                streamed.verify_first_report(source);
            });
            CHECK(pieces.accumulator.work().fallback_report_reads == 0);

            std::string payload;
            as_list[run] = held([&] {
                payload = list.update(host, 0);
                text.verify_report(0, payload);
            });
            CHECK(list.listed_rows == host.rows().size() + open_lots);

            // Each ledger accepts the other form: the same row bytes and digest.
            streamed.verify_report(0, payload);
            text.verify_first_report(source);
            for (auto* ledger : {&streamed, &text}) {
                bool refused = false;
                try {
                    ledger->verify_first_report([](ReportByteSink& sink) { sink.write("{}"); });
                } catch (const std::runtime_error&) {
                    refused = true;
                }
                CHECK(refused);
            }
        }
        // Above 1 MiB a report that arrives in pieces is stored as a BLOB; up to
        // that, and handed over as one text, it stays TEXT.
        CHECK(stored_type(streamed_path) == (run ? "blob" : "text"));
        CHECK(stored_type(text_path) == "text");
    }
    std::printf("bytes held for 1,000 and 10,000 trades: %zu and %zu in pieces, %zu and %zu as a list\n",
                in_pieces[0], in_pieces[1], as_list[0], as_list[1]);
    CHECK(as_list[1] > as_list[0] + 2 * allowance);
    CHECK(in_pieces[1] <= in_pieces[0] + allowance);
}

// What a closed trade costs in the engine while the first report is read. The
// visitor keeps nothing, and all report rows have room on the heap, where held()
// sees them.
void trades_read() {
    constexpr int lots[] = {20, 200}; // 1,000 and 10,000 closed trades on the same bars
    constexpr std::size_t row_bytes = 4 * allowance;
    std::size_t bytes[2] = {}, trades[2] = {};
    for (int run = 0; run < 2; ++run) {
        Warmed host(lots[run], warmup_bars, row_bytes);
        REQUIRE(host.cache_policy_for_run().output_cache_bytes == row_bytes);
        report::LiveReportVisitor visitor;
        visitor.trade = [&](std::size_t, const pf_trade_t&) { ++trades[run]; };
        visitor.security = [](std::size_t, const pf_security_diag_t&) {};
        visitor.name = [](std::size_t, std::string_view) {};
        visitor.point = [](std::size_t, const pf_equity_point_t&) {};
        visitor.hash = [](std::size_t, std::uint64_t) {};
        LiveReportAccumulator accumulator;
        bytes[run] = held([&] { accumulator.visit_update(host, 0, visitor); });
        CHECK(accumulator.work().fallback_report_reads == 0);
        CHECK(trades[run] == host.rows().size() + open_lots);
    }
    std::printf("bytes held while 1,000 and 10,000 closed trades are read: %zu and %zu "
                "(%.1f for each trade more)\n", bytes[0], bytes[1],
                (double(bytes[1]) - double(bytes[0])) / double(trades[1] - trades[0]));
    CHECK(bytes[1] <= bytes[0] + 64 * 1024);
}

// What a bar of the history costs while the first report is made and stored.
void bars_held() {
    constexpr int bars[] = {1000, 10000};
    constexpr int lots = 60; // both reports are above 1 MiB, so both are stored alike
    std::size_t in_pieces[2] = {}, as_list[2] = {};
    for (int run = 0; run < 2; ++run) {
        Directory directory;
        const auto streamed_path = directory.path + "/streamed.sqlite3";
        {
            Warmed host(lots, bars[run]);
            Reader pieces(directory.path, false), list(directory.path, false);
            Ledger streamed(streamed_path, deployment), text(directory.path + "/text.sqlite3", deployment);
            in_pieces[run] = held([&] {
                pieces.begin(host);
                streamed.verify_first_report([&](ReportByteSink& sink) { pieces.deltas.write_first(sink); });
            });
            CHECK(pieces.accumulator.work().fallback_report_reads == 0);
            as_list[run] = held([&] { text.verify_report(0, list.update(host, 0)); });
            CHECK(list.listed_points >= static_cast<std::size_t>(bars[run]));
            CHECK(list.listed_hashes >= static_cast<std::size_t>(bars[run]));
        }
        CHECK(stored_type(streamed_path) == "blob");
    }
    const double more = bars[1] - bars[0];
    std::printf("bytes held for 1,000 and 10,000 bars: %zu and %zu in pieces (%.0f for each bar more), "
                "%zu and %zu as a list (%.0f)\n",
                in_pieces[0], in_pieces[1], (double(in_pieces[1]) - double(in_pieces[0])) / more,
                as_list[0], as_list[1], (double(as_list[1]) - double(as_list[0])) / more);
    CHECK(as_list[1] > as_list[0] + 2 * allowance);
    CHECK(in_pieces[1] <= in_pieces[0] + allowance);
}

// A report stored as one text is held twice by SQLite. In pieces SQLite holds
// only its page cache, also under a byte budget, which otherwise keeps the pages
// of a transaction in memory until COMMIT. The budget still bounds the files, and
// one that is too small stores nothing. All of this also holds for a report that is
// too long for one value.
void text_held_by_sqlite(bool too_long) {
    std::optional<ShortValues> short_values;
    if (too_long) short_values.emplace();
    Directory directory;
    Warmed host(200);
    Reader pieces(directory.path, false);
    pieces.begin(host);
    const ReportPayloadSource source = [&](ReportByteSink& sink) { pieces.deltas.write_first(sink); };
    ReportStringSink whole;
    source(whole);
    const std::uint64_t text_bytes = whole.text.size();
    if (!too_long) {
        Ledger ledger(directory.path + "/whole.sqlite3", deployment);
        CHECK(held_by_sqlite([&] { ledger.verify_report(0, whole.text); }) > text_bytes);
    }
    std::uint64_t needed = 0;
    const auto refused = directory.path + "/refused.sqlite3";
    {
        Ledger ledger(refused, deployment, text_bytes);
        try {
            ledger.verify_first_report(source);
        } catch (const LedgerBudgetExceeded& refusal) {
            needed = refusal.used + refusal.requested;
        }
        CHECK(files_bytes(refused) <= text_bytes);
    }
    CHECK(needed > text_bytes);
    CHECK(stored_type(refused).empty());
    for (const std::uint64_t budget : {std::uint64_t{0}, needed}) {
        const auto path = directory.path + "/budget-" + std::to_string(budget) + ".sqlite3";
        {
            Ledger ledger(path, deployment, budget);
            const auto bytes = held_by_sqlite([&] { ledger.verify_first_report(source); });
            std::printf("bytes SQLite held for a first report of %llu: %zu\n",
                        static_cast<unsigned long long>(text_bytes), bytes);
            CHECK(bytes < text_bytes);
            CHECK(!budget || files_bytes(path) <= budget);
        }
        CHECK(stored_type(path) == "blob");
    }
}

// A large first report and its checkpoint both fit through the fixed buffers.
void checkpoint_attempt_held() {
    Directory directory;
    Warmed host(60);
    Reader pieces(directory.path, false);
    pieces.begin(host);
    LedgerOptions options;
    options.report_checkpoint_interval = 1;
    const auto path = directory.path + "/ledger.sqlite3";
    {
        Ledger ledger(path, deployment, options);
        ledger.verify_first_report([&](ReportByteSink& sink) { pieces.deltas.write_first(sink); });
        REQUIRE(stored_type(path) == "blob");
        host.next_input();
        const auto delta = pieces.update(host, 1);
        CHECK(held([&] { ledger.commit_input(0, "{}", 1, {}, delta); }) < allowance);
        // expectation corrected: one build failure -> none, because the fold streams cursor 0.
        CHECK(!ledger.checkpoint_diagnostic());
    }
    Ledger reopened(path, deployment, options);
    const auto expected = pieces.deltas.full_json();
    REQUIRE(expected.size() > allowance);
    CHECK(held([&] {
        REQUIRE(reopened.verified_report_checkpoint(1) == 1);
        reopened.verify_report_checkpoint(1, expected);
    }) < allowance);
}

template<class Try>
bool refused(Try attempt) {
    try {
        attempt();
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

// A first report, and a checkpoint over it, that are too long for one value of the ledger lie there in parts.
// Everything else is as in a ledger that has them whole: each digest, what a later start compares, and what is
// exported, with the checkpoint and without it.
void longer_than_one_value() {
    Directory directory;
    Warmed host(200);
    Reader pieces(directory.path, false);
    pieces.begin(host);
    ReportStringSink first;
    pieces.deltas.write_first(first);
    REQUIRE(first.text.size() > 4 * allowance);
    host.next_input();
    const auto delta = pieces.update(host, 1);
    const auto expected = pieces.deltas.full_json();
    const auto as_source = [](const std::string& text) {
        return ReportPayloadSource([&text](ReportByteSink& sink) { sink.write(text); });
    };
    LedgerOptions options;
    options.report_checkpoint_interval = 1;
    const auto two_starts = [&](const std::string& path) {
        for (int start = 0; start < 2; ++start) {
            Ledger ledger(path, deployment, options);
            std::size_t on_the_heap = 0;
            const auto in_sqlite = held_by_sqlite([&] {
                on_the_heap = held([&] {
                    ledger.verify_first_report(as_source(first.text));
                    ledger.commit_input(0, "{}", 1, {}, delta);
                });
            });
            CHECK(on_the_heap < first.text.size() && in_sqlite < first.text.size());
            CHECK(!ledger.checkpoint_diagnostic());
            CHECK(ledger.verified_report_checkpoint(1) == 1);
            ledger.verify_report_checkpoint(1, as_source(expected));
        }
    };
    const auto whole = directory.path + "/whole.sqlite3", parts = directory.path + "/parts.sqlite3";
    two_starts(whole);
    {
        const ShortValues short_values;
        two_starts(parts);
    }
    // Only a ledger that needs it gets the table of the parts.
    constexpr auto tables = "SELECT COUNT(*) FROM sqlite_master WHERE type='table'";
    CHECK(told(whole, tables) == "13");
    CHECK(told(parts, tables) == "14");
    CHECK(std::stoi(told(parts, "SELECT COUNT(*) FROM report_parts")) > 8);
    for (const char* sql : {"SELECT group_concat(digest) FROM report_integrity",
                            "SELECT group_concat(payload_hash) FROM report_checkpoints"})
        CHECK(told(parts, sql) == told(whole, sql));
    for (const std::uint64_t cursor : {0, 1}) {
        const auto exported = LedgerView(whole).report_json(cursor);
        CHECK(LedgerView(parts).report_json(cursor) == exported);
        CHECK(LedgerView(parts).report_json_full(cursor) == exported);
        CHECK(!cursor || exported == expected);
    }
    // Another report of the same length is refused, and so is a ledger with a part that has changed.
    {
        auto other = first.text;
        other.back() = ' ';
        Ledger ledger(parts, deployment, options);
        CHECK(refused([&] { ledger.verify_first_report(as_source(other)); }));
    }
    sqlite3* database = nullptr;
    REQUIRE(sqlite3_open(parts.c_str(), &database) == SQLITE_OK);
    CHECK(sqlite3_exec(database, "DROP TRIGGER report_part_no_update;"
                                 "UPDATE report_parts SET payload=zeroblob(length(payload)) WHERE part_id=2",
                       nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(database);
    CHECK(refused([&] { LedgerView(parts).report_json(0); }));
}
}  // namespace

int main() {
    // Before the first ledger opens SQLite: count what it holds, whatever its build's default.
    CHECK(sqlite3_config(SQLITE_CONFIG_MEMSTATUS, 1) == SQLITE_OK);
    for (const int lots : {0, 2})
        for (const bool v2 : {false, true})
            for (const bool whole_report : {false, true})
                test("the same bytes", [&] { same_bytes(lots, v2, whole_report); });
    for (const bool whole_report : {false, true})
        test("a report of the host's own marks", [&] { at_own_marks(whole_report); });
    test("the rows held at once", rows_held);
    test("the closed trades the engine holds at once", trades_read);
    test("the bars held at once", bars_held);
    test("the text SQLite holds", [] { text_held_by_sqlite(false); });
    test("a checkpoint above a large first report", checkpoint_attempt_held);
    test("a report too long for one value", longer_than_one_value);
    test("what SQLite holds of a report too long for one value", [] { text_held_by_sqlite(true); });
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
