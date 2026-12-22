// The first live report after a warm-up carries every trade the warm-up closed.
// The runner takes those rows one at a time: ten times the trades must not hold
// more memory, and the bytes are those of the form that returns them as a list.
// This counts live bytes requested through new. SQLite asks malloc, so what the
// database itself holds is invisible here.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include "../src/live_report.hpp"
#include "../src/native_execution_consumer.hpp"
#include "../runner/report.hpp"
#include "../runner/store.hpp"
#include "native_report_truth_fixture.hpp"

#include <sqlite3.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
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

// Closes round_trips * lots trades, then holds open_lots lots at the end of the
// warm-up and sells them on the next bar. The number of bars is always the
// same, so the equity curve does not differ between two runs.
struct Warmed final : Host {
    explicit Warmed(int lots) {
        auto config = l2_fixture::report_spec("live-first-read");
        config.report_policy = NativeReportPolicy::KernelRecorded;
        config.initial_capital = 1e9;
        calculation = [lots](Host& host) {
            const int i = host.calculations - 1;
            const bool held = host.physical_position().signed_units != 0.0;
            if (i > 2 * round_trips || i % 2) {
                if (held) put(host, flat());
                return;
            }
            const int orders = i == 2 * round_trips ? static_cast<int>(open_lots) : lots;
            for (int n = 0; n < orders; ++n) put(host, tx(1));
        };
        REQUIRE(configure_native(config).status == NativeSetupStatus::Applied);
        const auto bars = l2_fixture::feed(warmup_bars);
        REQUIRE(stream_begin(bars.data(), warmup_bars, "1", "1"));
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
        REQUIRE(stream_push_bar(l2_fixture::feed(warmup_bars + 1).back()));
        mark();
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
    // The rows as one list.
    std::string update(Host& host, std::uint64_t cursor) {
        const auto patch = accumulator.update(host, cursor);
        listed_rows = patch.trades.rows.size();
        return deltas.update(patch, deployment, cursor, host.stream_state_hash());
    }
    std::size_t listed_rows = 0;
};

void same_bytes(int lots, bool v2) {
    Directory directory;
    Warmed host(lots);
    Reader pieces(directory.path, v2), list(directory.path, v2);
    pieces.begin(host);
    const auto payload = list.update(host, 0);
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

std::string stored_type(const std::string& ledger) {
    sqlite3* database = nullptr;
    sqlite3_stmt* row = nullptr;
    REQUIRE(sqlite3_open_v2(ledger.c_str(), &database, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_prepare_v2(database, "SELECT typeof(payload) FROM report_snapshots "
                                         "WHERE input_cursor=0", -1, &row, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_step(row) == SQLITE_ROW);
    const std::string type(reinterpret_cast<const char*>(sqlite3_column_text(row, 0)));
    sqlite3_finalize(row);
    sqlite3_close(database);
    return type;
}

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
            LedgerOptions options;
            options.stream_large_checkpoints = true;
            Ledger streamed(streamed_path, deployment, options), text(text_path, deployment);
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
        // Above 1 MiB a ledger that streams large values stores a BLOB, as it
        // does for a checkpoint; every other row stays TEXT.
        CHECK(stored_type(streamed_path) == (run ? "blob" : "text"));
        CHECK(stored_type(text_path) == "text");
    }
    std::printf("bytes held for 1,000 and 10,000 trades: %zu and %zu in pieces, %zu and %zu as a list\n",
                in_pieces[0], in_pieces[1], as_list[0], as_list[1]);
    CHECK(as_list[1] > as_list[0] + 2 * allowance);
    CHECK(in_pieces[1] <= in_pieces[0] + allowance);
}
}  // namespace

int main() {
    for (const int lots : {0, 2})
        for (const bool v2 : {false, true})
            test("the same bytes", [&] { same_bytes(lots, v2); });
    test("the rows held at once", rows_held);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
