// A run that calculates on every history tick keeps one coverage row for each
// chart bar. The rows wait on scratch: a tenfold run must not hold more
// memory, and the report's text must keep every byte.
// This counts live bytes requested through new; direct calls to malloc are invisible.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/pineforge.h>
#include <pineforge/cache_policy.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using namespace pineforge::source;
namespace heap = global_allocation;

constexpr int short_run = 500;
constexpr int long_run = 10 * short_run;
// The default window of the store that holds the rows. The limit keeps the
// windows of the other stores small, so that the short run fills them too.
constexpr std::size_t row_window = CacheDefaults::NativeWindows{}.diagnostic_cache_bytes;
constexpr std::uint64_t memory_limit = 1 << 20;

struct EveryTick final : PineStrategyHost {
    int calculations = 0;

    explicit EveryTick(bool enabled = true) {
        PineStrategyConfig config{};
        config.calc_on_every_history_tick = enabled;
        config.varip_storage = PineVaripStorage::OutsideStore;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_string("currency", "USD");
    }
    void snapshot_script_state() override {}
    void restore_script_state() override {}
    void commit_script_state() override {}
    void on_source_bar(const Bar&) override { ++calculations; }

    void walk(const std::vector<Bar>& bars) {
        run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    }
};

// One-minute bars from the start of 1970. Each walks 100, 102, 96 and 99.
std::vector<Bar> minutes(int count) {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i)
        bars.push_back({100, 102, 96, 99, 10, std::int64_t{i} * 60000});
    return bars;
}

// Prints only where two texts part: the text of a long run has millions of bytes.
bool same_text(const std::string& actual, const std::string& expected) {
    if (actual == expected) return true;
    std::size_t at = 0;
    while (at < actual.size() && at < expected.size() && actual[at] == expected[at]) ++at;
    const auto from = at < 60 ? 0 : at - 60;
    std::cerr << "FAIL coverage text of " << actual.size() << " bytes, expected " << expected.size()
              << ", differs at byte " << at << ":\n  " << actual.substr(from, 160)
              << "\nexpected:\n  " << expected.substr(from, 160) << '\n';
    return false;
}

// The report's coverage text of a run over minutes(count).
std::string report_text(int count) {
    std::string out = R"([{"args":{"rows":[)";
    for (int i = 0; i < count; ++i) {
        const auto open = std::to_string(std::int64_t{i} * 60000);
        const auto end = std::to_string((std::int64_t{i} + 1) * 60000);
        if (i) out += ',';
        out += R"({"chart_open_ms":)" + open + R"(,"chart_end_ms":)" + end
            + R"(,"available_from_ms":)" + open + R"(,"available_to_ms":)" + end
            + R"(,"missing_from_ms":null,"missing_to_ms":null,"session":"24x7","timezone":"UTC",)"
              R"("required_input_clock":"1m","actual_input_clock":"1m","lower_clock":"none",)"
              R"("path_kind":"chart OHLC only","phase":"unavailable","reason":"","required_slots":0,)"
              R"("actual_slots":0,"required_points":4,"actual_points":4,"bodies":4,"observations":[)";
        const char* const quotes[] = {",100]", ",102]", ",96]", ",99]"};
        for (int k = 0; k < 4; ++k)
            out += (k ? ",[" : "[") + std::to_string(4 * i + k + 1) + quotes[k];
        out += "]}";
    }
    return out + R"(]},"code":"history_tick_coverage"}])";
}

// A run that stopped early or lost a row proves nothing about memory.
bool finished(EveryTick& host, int count) {
    const char* read = strategy_get_run_warnings(static_cast<BacktestEngine*>(&host));
    const auto rows = host.history_tick_coverage().size();
    if (host.last_run_status() == 0 && host.last_error().empty() && host.calculations == 4 * count
        && rows == static_cast<std::size_t>(count) && read && same_text(read, report_text(count)))
        return true;
    std::cerr << "NOT COMPARED: " << count << " bars, status " << host.last_run_status()
              << "/0, error '" << host.last_error() << "'/'', calculations " << host.calculations
              << '/' << 4 * count << ", rows " << rows << '/' << count << '\n';
    return false;
}

struct Sample {
    std::size_t held = 0, highest = 0;
    bool complete = false;
};

// Counts from before the host exists, so that nothing the run keeps is missed.
// The price bars belong to the caller and are not counted.
Sample measure(int count) {
    const auto bars = minutes(count);
    Sample sample;
    // Never reset the live count: a block of this run may be freed later.
    const auto before = heap::peak_bytes = heap::live_bytes;
    heap::recording = true;
    {
        EveryTick host;
        const pf_cache_policy_entry_v1 entry{PF_CACHE_KIND_TOTAL_MEMORY, 0, memory_limit};
        const pf_cache_policy_v1 policy{sizeof(policy), 1, 1, &entry, {}};
        const bool ready =
            strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&host), &policy) == 0
            && host.set_equity_report_mode(ReportMode::SUMMARY_ONLY) == PF_REPORT_MODE_ACCEPTED;
        if (!ready) std::cerr << "NOT COMPARED: the limit or the summary report was refused\n";
        host.walk(bars);
        sample.held = heap::live_bytes - before;
        sample.highest = heap::peak_bytes - before;
        sample.complete = ready && finished(host, count);
    }
    heap::recording = false;
    return sample;
}

bool same_memory(std::size_t Sample::*bytes, const char* what) {
    // The first run also fills what the process keeps, such as time zones.
    if (!measure(3).complete) return false;
    const auto few = measure(short_run), many = measure(long_run);
    if (!few.complete || !many.complete) return false;
    std::cout << what << ": " << few.*bytes << " bytes for " << short_run << " bars, "
              << many.*bytes << " bytes for " << long_run << " bars\n";
    if (many.*bytes <= few.*bytes + row_window) return true;
    std::cerr << "FAIL " << what << " grows with the run; one window is " << row_window << " bytes\n";
    return false;
}

bool memory_held() { return same_memory(&Sample::held, "memory held after the run"); }
bool memory_highest() { return same_memory(&Sample::highest, "highest memory during the run"); }

// The whole text of three bars. The fields and their order are those of its
// readers, scripts/run_strategy.py and scripts/verify_corpus.py.
bool three_bars() {
    const std::string expected =
        R"([{"args":{"rows":[)"
        R"({"chart_open_ms":0,"chart_end_ms":60000,"available_from_ms":0,"available_to_ms":60000,)"
        R"("missing_from_ms":null,"missing_to_ms":null,"session":"24x7","timezone":"UTC",)"
        R"("required_input_clock":"1m","actual_input_clock":"1m","lower_clock":"none",)"
        R"("path_kind":"chart OHLC only","phase":"unavailable","reason":"","required_slots":0,)"
        R"("actual_slots":0,"required_points":4,"actual_points":4,"bodies":4,)"
        R"("observations":[[1,100],[2,102],[3,96],[4,99]]},)"
        R"({"chart_open_ms":60000,"chart_end_ms":120000,"available_from_ms":60000,"available_to_ms":120000,)"
        R"("missing_from_ms":null,"missing_to_ms":null,"session":"24x7","timezone":"UTC",)"
        R"("required_input_clock":"1m","actual_input_clock":"1m","lower_clock":"none",)"
        R"("path_kind":"chart OHLC only","phase":"unavailable","reason":"","required_slots":0,)"
        R"("actual_slots":0,"required_points":4,"actual_points":4,"bodies":4,)"
        R"("observations":[[5,100],[6,102],[7,96],[8,99]]},)"
        R"({"chart_open_ms":120000,"chart_end_ms":180000,"available_from_ms":120000,"available_to_ms":180000,)"
        R"("missing_from_ms":null,"missing_to_ms":null,"session":"24x7","timezone":"UTC",)"
        R"("required_input_clock":"1m","actual_input_clock":"1m","lower_clock":"none",)"
        R"("path_kind":"chart OHLC only","phase":"unavailable","reason":"","required_slots":0,)"
        R"("actual_slots":0,"required_points":4,"actual_points":4,"bodies":4,)"
        R"("observations":[[9,100],[10,102],[11,96],[12,99]]})"
        R"(]},"code":"history_tick_coverage"}])";
    EveryTick host;
    host.walk(minutes(3));
    const char* read = strategy_get_run_warnings(static_cast<BacktestEngine*>(&host));
    return same_text(read ? read : "", expected);
}

// The same readers: absent numbers, a quote that is not a number and a text
// that needs an escape.
bool written_bytes() {
    HistoryTickCoverage first, second;
    first.chart_open_ms = 60000;
    first.chart_end_ms = 120000;
    first.session = "24x7";
    first.timezone = "a\"b";
    first.path_kind = "retained lower";
    first.required_slots = 2;
    first.bodies = 3;
    first.observations = {{7, 100.5}, {8, std::numeric_limits<double>::quiet_NaN()}};
    second.reason = "missing lower-timeframe feed";
    const std::string expected =
        "[{\"chart_open_ms\":60000,\"chart_end_ms\":120000,\"available_from_ms\":null,"
        "\"available_to_ms\":null,\"missing_from_ms\":null,\"missing_to_ms\":null,"
        "\"session\":\"24x7\",\"timezone\":\"a\\\"b\",\"required_input_clock\":\"\","
        "\"actual_input_clock\":\"\",\"lower_clock\":\"\",\"path_kind\":\"retained lower\","
        "\"phase\":\"unavailable\",\"reason\":\"\",\"required_slots\":2,\"actual_slots\":null,"
        "\"required_points\":null,\"actual_points\":null,\"bodies\":3,"
        "\"observations\":[[7,100.5],[8,null]]},"
        "{\"chart_open_ms\":null,\"chart_end_ms\":null,\"available_from_ms\":null,"
        "\"available_to_ms\":null,\"missing_from_ms\":null,\"missing_to_ms\":null,"
        "\"session\":\"\",\"timezone\":\"\",\"required_input_clock\":\"\","
        "\"actual_input_clock\":\"\",\"lower_clock\":\"\",\"path_kind\":\"unavailable\","
        "\"phase\":\"unavailable\",\"reason\":\"missing lower-timeframe feed\","
        "\"required_slots\":null,\"actual_slots\":null,\"required_points\":null,"
        "\"actual_points\":null,\"bodies\":null,\"observations\":[]}]";
    return same_text(history_tick_coverage_json({first, second}), expected)
        && same_text(history_tick_coverage_json({}), "[]");
}

bool whole_text() {
    const bool report = three_bars(), special = written_bytes();
    return report && special;
}

struct Pieces {
    std::string text;
    int calls = 0, stop_at = 0;
};

int take_piece(void* context, const char* text, std::uint64_t size) {
    auto& pieces = *static_cast<Pieces*>(context);
    pieces.text.append(text, size);
    return ++pieces.calls == pieces.stop_at ? 7 : 0;
}

// The header's words on strategy_write_run_warnings_v1: the getter's text in
// pieces, and the answers it gives.
bool text_in_pieces() {
    EveryTick host, plain(false), unused;
    host.walk(minutes(short_run));
    plain.walk(minutes(3));
    const std::string expected = report_text(short_run);
    auto* const handle = static_cast<BacktestEngine*>(&host);
    bool ok = true;
    const auto check = [&](bool good, const char* what) {
        if (!good) std::cerr << "FAIL " << what << '\n';
        ok &= good;
    };

    Pieces first, again, stopped;
    check(strategy_write_run_warnings_v1(handle, take_piece, &first) == 0 && first.calls > 1
              && same_text(first.text, expected), "the pieces before anyone asked for the whole text");
    const char* read = strategy_get_run_warnings(handle);
    check(same_text(read ? read : "", expected), "the whole text after its pieces");
    check(strategy_write_run_warnings_v1(handle, take_piece, &again) == 0
              && same_text(again.text, expected), "the pieces after the whole text");

    stopped.stop_at = 2;
    check(strategy_write_run_warnings_v1(handle, take_piece, &stopped) == 7 && stopped.calls == 2,
          "an answer of 7 at the second piece ends it");
    for (EveryTick* none : {&plain, &unused}) {
        Pieces pieces;
        check(strategy_write_run_warnings_v1(static_cast<BacktestEngine*>(none), take_piece, &pieces) == 0
                  && pieces.text == "[]", "a host without warnings");
    }
    check(strategy_write_run_warnings_v1(nullptr, take_piece, &again) == -1
              && strategy_write_run_warnings_v1(handle, nullptr, nullptr) == -1, "a missing argument");
    return ok;
}

// A run refused before its first calculation reports one row, the first that
// failed, and how many rows there are. The magnifier wants bars of 30 seconds
// on a chart of five minutes, and bars of a minute are too long for it.
bool refused_run() {
    const auto bars = minutes(15);
    EveryTick host;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "5", true);
    const std::string row =
        R"([{"chart_open_ms":0,"chart_end_ms":300000,"available_from_ms":0,)"
        R"("available_to_ms":300000,"missing_from_ms":0,"missing_to_ms":300000,)"
        R"("session":"24x7","timezone":"UTC","required_input_clock":"30s","actual_input_clock":"1m",)"
        R"("lower_clock":"30s","path_kind":"unavailable","phase":"aligned open",)"
        R"("reason":"missing lower-timeframe feed","required_slots":10,)"
        R"("actual_slots":0,"required_points":40,"actual_points":null,"bodies":null,)"
        R"("observations":[],"coverage_rows":3}])";
    // The arguments of a failure carry the rows as a string.
    std::string expected = R"("history_tick_coverage":")";
    for (const char c : row) {
        if (c == '"') expected += '\\';
        expected += c;
    }
    expected += '"';
    const std::string code = run_failure_code_of(host), facts = run_failure_args_of(host);
    if (code == "run_options_rejected" && host.calculations == 0
        && facts.find(expected) != std::string::npos) return true;
    std::cerr << "FAIL refused run: code " << code << ", calculations " << host.calculations
              << "/0, arguments\n  " << facts << "\nexpected in them\n  " << expected << '\n';
    return false;
}

// A market that trades round the clock can be without a bar: behind the early end of a date with
// hours of its own, on a day off, at a weekend that its hours leave out, and where one is missing.
// The chart has the bars that are there, as in a run that calculates once a bar.
bool closed_time() {
    constexpr std::int64_t hour = 3'600'000;
    // The bars are hours from Thursday, 1 January 1970, on. None opens from `from` until `until`.
    struct Case { const char *name, *hours; bool lists; int from, until; };
    const Case cases[]{
        {"an early end and a day off", "24x7", true, 13, 48},
        {"a weekend", "24x7:23456", false, 48, 96},
    };
    bool ok = true;
    for (const auto& c : cases)
        for (const int lost : {0, 1}) {
            std::vector<Bar> bars;
            for (int i = 0; i < c.until + 24; ++i)
                if (i < c.from || i >= c.until + lost) bars.push_back({100, 102, 96, 99, 10, i * hour});
            EveryTick host;
            host.set_syminfo_session(c.hours);
            const bool told = !c.lists || (host.add_session_correction(19700101, "0000-1300")
                                           && host.add_session_holiday(19700102));
            if (told) host.run(bars.data(), static_cast<int>(bars.size()), "60", "60", false);
            if (told && host.last_error().empty()
                && host.calculations == 4 * static_cast<int>(bars.size())) continue;
            std::cerr << "FAIL " << c.name << (lost ? ", without the bar behind it" : "")
                      << (told ? "" : ", but the lists were refused") << ": expected " << 4 * bars.size()
                      << " calculations; got code " << run_failure_code_of(host) << ", error '"
                      << host.last_error() << "', " << host.calculations << " calculations\n";
            ok = false;
        }
    return ok;
}

// A chart that is joined from shorter inputs has the bars that it has in a run that calculates once
// a bar: where the hours pause inside one, where their close counts for a moment longer than the
// inputs go, where an input is missing, and beside early and late inputs.
bool paused_hours() {
    constexpr std::int64_t minute = 60'000;
    struct Case {
        const char *name, *hours;
        int step;                                    // the minutes of an input
        const char* chart;
        std::vector<std::pair<int, int>> stretches;  // a day's inputs, from one time until before another
        int bars;                                    // of the chart, on each day
        int lost;                                    // an input that the second run is without
        bool magnified = false;
    };
    constexpr char pause[] = "1000-1200U1245-1500", longer[] = "0845-1345E0845-1346";
    const Case cases[]{
        {"a pause inside a bar of the chart", "0930-1200U1300-1600", 15, "240",
         {{930, 1200}, {1300, 1600}}, 2, 1300},
        {"an input whose bar opens in the pause", pause, 30, "240",
         {{1000, 1200}, {1230, 1500}}, 2, 1230},
        {"the same input with the time of the first trade", pause, 30, "240",
         {{1000, 1200}, {1245, 1246}, {1300, 1500}}, 2, 1245},
        {"a bar of the chart that opens in the pause", pause, 30, "120",
         {{1000, 1200}, {1230, 1500}}, 3, 1230},
        {"a minute that belongs to the last input", longer, 1, "15", {{845, 1345}}, 20, 1344},
        {"the same minute with an input of its own", longer, 1, "15", {{845, 1346}}, 20, 1343},
        {"the first input of a bar round the clock", "24x7", 15, "60", {{0, 2400}}, 24, 1200},
        {"early and late inputs beside the hours", "0930-1600", 30, "60", {{800, 1830}}, 11, 1630},
        {"the same with the magnifier", "0930-1600", 5, "60", {{800, 1830}}, 11, 1630, true},
    };
    const auto minutes_of = [](int clock) { return clock / 100 * 60 + clock % 100; };
    bool ok = true;
    for (const auto& c : cases)
        for (const bool lost : {false, true}) {
            // Thursday, 1 January 1970, and the Friday behind it, which loses the input.
            std::vector<Bar> bars;
            for (const int day : {0, 1})
                for (const auto& stretch : c.stretches)
                    for (int at = minutes_of(stretch.first); at < minutes_of(stretch.second); at += c.step)
                        if (!lost || day == 0 || at != minutes_of(c.lost))
                            bars.push_back({100, 102, 96, 99, 10, (day * 1440 + at) * minute});
            EveryTick every, once(false);
            for (EveryTick* host : {&every, &once}) {
                host->set_syminfo_session(c.hours);
                host->run(bars.data(), static_cast<int>(bars.size()), std::to_string(c.step), c.chart, c.magnified);
            }
            // The report has a row for each bar of the chart, with the points at which it was calculated.
            const auto& rows = every.history_tick_coverage();
            bool walked = rows.size() == static_cast<std::size_t>(once.calculations);
            int points = 0;
            for (const auto& row : rows) {
                walked = walked && row.reason.empty() && row.bodies == row.actual_points;
                points += row.actual_points;
            }
            if (once.last_error().empty() && every.last_error().empty() && walked && points > 0
                && every.calculations == points && (c.magnified || points == 4 * once.calculations)
                && (lost || once.calculations == 2 * c.bars)) continue;
            std::cerr << "FAIL " << c.name << (lost ? ", without an input" : "") << ": once a bar "
                      << once.calculations << " calculations of " << 2 * c.bars << ", error '" << once.last_error()
                      << "'; at every tick " << every.calculations << " at " << points << " points of "
                      << rows.size() << " bars, code " << run_failure_code_of(every) << ", error '"
                      << every.last_error() << "'\n";
            ok = false;
        }
    return ok;
}

// Without a folder for scratch every script run is refused at its start. The
// coverage rows change nothing about that.
bool run_without_folder() {
    ::unsetenv("PINEFORGE_COMMAND_SCRATCH_DIR");
    ::setenv("TMPDIR", "/dev/null/missing", 1);
    bool ok = true;
    for (const bool every_tick : {false, true}) {
        EveryTick host(every_tick);
        host.walk(minutes(short_run));
        const std::string code = run_failure_code_of(host), facts = run_failure_args_of(host);
        if (code == "scratch_io_failed" && facts == "{}" && !host.last_error().empty()
            && host.calculations == 0) continue;
        std::cerr << "FAIL without a scratch folder, every tick " << every_tick << ": code " << code
                  << ", arguments " << facts << ", error '" << host.last_error()
                  << "', calculations " << host.calculations << "/0\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main(int argc, char** argv) {
    const std::string_view row = argc == 2 ? argv[1] : "";
    if (row == "held") return memory_held() ? 0 : 1;
    if (row == "highest") return memory_highest() ? 0 : 1;
    if (row == "text") return whole_text() ? 0 : 1;
    if (row == "pieces") return text_in_pieces() ? 0 : 1;
    if (row == "refused") return refused_run() ? 0 : 1;
    if (row == "closed") {
        const bool days = closed_time(), pauses = paused_hours();
        return days && pauses ? 0 : 1;
    }
    if (row == "no_folder") return run_without_folder() ? 0 : 1;
    std::cerr << "usage: test_history_tick_coverage_rows held|highest|text|pieces|refused|closed|no_folder\n";
    return 1;
}
