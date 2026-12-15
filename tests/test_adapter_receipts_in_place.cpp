// R5 lane PERF-P4: the Pine adapter reads its receipts in place, and every
// value the reads feed is the one the materialised reads fed.
//
// The recording predates the order machine. The adapter read command events
// in place and advanced its cursor to the high water of native_events().
// The machine publishes settled executions to that same journal. Read its
// commandless tail in place and check the adapter's own cursors separately:
// both still enter the broker-state hash (pine_state_hash.cpp).
//
//   * receipt-heavy scenarios, each with the magnifier off and on -- a
//     declined in-position reversal that kills its bracket while the bracket's
//     stop is touched on the same bar and is re-issued later; the margin call
//     that revives such a bracket and the one whose revived stop cascades;
//     brackets whose filled leg cancels its siblings from inside the read
//     (the read appends while it is visited) and entries cancelled with their
//     pending brackets; cancel and reduce groups; a stop-limit activation --
//   * at every source bar, both cursors; at every hash the host folds (every
//     recorded report point and the final read), both cursors again; every
//     recorded broker-state hash row; the final scalar and every trade --
//
// observed on engine main fc7aad62 (the tree before this lane) and pinned
// here. Portability follows test_adapter_recording_hash_witness.cpp: the
// projection folds one fixed execution hash instead of the consumer's
// continuation (which folds tzdata content), and every price sits on its tick.
//
// And one property the materialised read could not have: a receipt read over
// a span that holds driver points and account rows but no command -- what two
// of a quiet bar's three reads see -- allocates nothing. This half FAILS on
// fc7aad62 (each such read built a vector), which is this row's fail-before.
//
// Provenance of the pinned data: this TU, compiled unchanged against the
// fc7aad62 library with -DPINEFORGE_P4_HARVEST, which prints the observed
// values as the initializers below instead of checking them (the allocation
// half is skipped there). Rebuild them the same way; never edit one by hand.
//
// INT28 re-harvested them the same way on the integrated tree (main 962960b3
// and the wave-J picks): the Revive, Groups and StopLimit scenarios move
// (Groups and StopLimit with the magnifier off and on) -- at lane
// W3B-ENG-GRID's F02 picks (every reducing fill books the close ledger, and a
// close site's fill books its first call's id; tests/fixtures/grid_close), at
// the pick of lane W8A-SIGSTATE-1's R-B (a pending LIMIT entry no longer counts
// against pyramiding) and, with three of Groups' trades, at lane
// R1-CONSOLIDATE's R-A (the buy LIMIT entries an opening price reached fill
// after the MARKET orders, lowest limit first; tests/fixtures/open_fill_order).
// The note above the pinned data lists each declaration with its picks; an
// instrumented copy of the adapter prints each rule's marker in its scenario,
// and the same harvest against main reproduces every old value.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/native_execution_consumer.hpp"

// Counts the heap allocations of the commandless read: every replaceable
// form, one allocator.
#include "global_allocation_replacement.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>

namespace {
using namespace pineforge;

int failures = 0;
int checks = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

// The adapter's two receipt cursors are private; read them the way
// test_l8c_adapter_ordering.cpp reads the adapter's tables.
template <class Tag, typename Tag::type Member>
struct PrivateAccess {
    friend typename Tag::type access(Tag) { return Member; }
};
struct ReceiptCursorTag {
    using type = std::uint64_t source::PineExecutionAdapter::*;
    friend type access(ReceiptCursorTag);
};
template struct PrivateAccess<ReceiptCursorTag, &source::PineExecutionAdapter::receipt_cursor_>;
struct TerminalCursorTag {
    using type = std::uint64_t source::PineExecutionAdapter::*;
    friend type access(TerminalCursorTag);
};
template struct PrivateAccess<TerminalCursorTag,
                              &source::PineExecutionAdapter::terminal_receipt_cursor_>;

constexpr std::uint64_t kProbeExecutionHash = 0x5eed1234abcd00f4ull;
constexpr std::int64_t T = 1736121600000LL;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();

enum class Scenario { Declined, Revive, Cascade, Brackets, Groups, StopLimit, Quiet };

const char* name_of(Scenario scenario) {
    switch (scenario) {
    case Scenario::Declined: return "Declined";
    case Scenario::Revive: return "Revive";
    case Scenario::Cascade: return "Cascade";
    case Scenario::Brackets: return "Brackets";
    case Scenario::Groups: return "Groups";
    case Scenario::StopLimit: return "StopLimit";
    case Scenario::Quiet: return "Quiet";
    }
    return "?";
}

Bar mk(int index, double o, double h, double l, double c) {
    return {o, h, l, c, 1.0, T + static_cast<std::int64_t>(index) * 60000};
}

// A triangular wave in quarter steps, the recording witness's tape.
std::vector<Bar> wave(int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const int phase = i % 8;
        const int triangle = phase < 4 ? phase : 8 - phase;
        const double p = 100.0 + 0.5 * triangle + 0.25 * (i % 3);
        bars.push_back(mk(i, p, p + 0.5, p - 0.5, p + 0.25));
    }
    return bars;
}

std::vector<Bar> feed(Scenario scenario) {
    switch (scenario) {
    case Scenario::Declined:
        // LONG 100 @100 (bar 1), bar 1 closes 110 and the short reversal
        // queued there declines at bar 2's +1 gap; bar 2 touches the 90 stop
        // (the killed bracket must not fill), bar 5 re-issues it at 95 and
        // bar 6 crosses it.
        return {mk(0, 100, 100, 100, 100), mk(1, 100, 112, 99, 110),
                mk(2, 111, 112, 89, 111), mk(3, 111, 112, 88, 111),
                mk(4, 110, 110, 110, 110), mk(5, 110, 110, 110, 110),
                mk(6, 96, 97, 89, 95), mk(7, 95, 95, 95, 95),
                mk(8, 95, 96, 94, 95), mk(9, 95, 95, 95, 95)};
    case Scenario::Revive:
    case Scenario::Cascade:
        // A 5x short opens 100 @100 and bar 3's spike margin-calls a partial
        // that revives its dormant bracket. Cascade: the long reversal
        // declined at bar 2's +1 gap, and the revived stop 150 is marketable
        // at the call's own price. Revive: the reversal declines at the spike
        // bar's own open, so the call's revival reads that same-bar decline
        // first; the revived stop 180 fills on bar 4.
        return {mk(0, 100, 100, 100, 100), mk(1, 100, 101, 90, 90),
                mk(2, 91, 91, 91, 91), mk(3, 165, 170, 160, 168),
                scenario == Scenario::Revive ? mk(4, 175, 185, 170, 180)
                                             : mk(4, 168, 168, 168, 168),
                mk(5, 170, 171, 169, 170), mk(6, 170, 170, 170, 170)};
    case Scenario::Quiet:
        return wave(16);
    default:
        return wave(40);
    }
}

class WitnessHost final : public source::PineStrategyHost {
public:
    explicit WitnessHost(Scenario scenario) : scenario_(scenario) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        source::PineStrategyConfig config;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.0;
        config.initial_capital = 10000.0;
        switch (scenario) {
        case Scenario::Declined:
        case Scenario::Revive:
        case Scenario::Cascade:
            set_syminfo_mintick(0.01);
            set_syminfo_metadata("qty_step", 0.0001);
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = 100.0;
            config.pyramiding = 1;
            if (scenario != Scenario::Declined) config.margin_short = 20.0;
            set_margin_call_enabled(scenario != Scenario::Declined);
            break;
        default:
            set_syminfo_mintick(0.25);
            config.default_qty_type = static_cast<int>(QtyType::FIXED);
            config.default_qty_value = 2.0;
            config.pyramiding = 2;
            config.commission_value = 1.0;
            break;
        }
        configure_pine_strategy(config);
        set_broker_state_hash_recording(true);
    }

    std::uint64_t broker_state_hash_projection() const override {
        return broker_state_hash_from_execution_hash(kProbeExecutionHash);
    }

    // Every hash this host folds: the recorded report points and the reads.
    void hash_host_extension(BrokerStateHashSink& sink) const override {
        source::PineStrategyHost::hash_host_extension(sink);
        folded.push_back(receipt_cursor());
        folded.push_back(terminal_cursor());
    }

    std::uint64_t receipt_cursor() const { return adapter_.*access(ReceiptCursorTag{}); }
    std::uint64_t terminal_cursor() const { return adapter_.*access(TerminalCursorTag{}); }

    mutable std::vector<std::uint64_t> folded;
    std::vector<std::uint64_t> at_bar;

    void on_source_bar(const Bar& bar) override {
        at_bar.push_back(receipt_cursor());
        at_bar.push_back(terminal_cursor());
        const int i = pine_bar_index();
        switch (scenario_) {
        case Scenario::Declined: declined(i); break;
        case Scenario::Revive: revive(i, 180.0, 2); break;
        case Scenario::Cascade: revive(i, 150.0, 1); break;
        case Scenario::Brackets: brackets(i, bar); break;
        case Scenario::Groups: groups(i, bar); break;
        case Scenario::StopLimit: stop_limit(i, bar); break;
        case Scenario::Quiet: quiet(i); break;
        }
    }

private:
    void declined(int i) {
        if (i == 0) strategy_entry("L", true);
        if (i == 1) {
            strategy_exit("X", "L", kNa, 90.0, kNa, kNa, kNa, 100.0, "");
            strategy_entry("S", false);
        }
        if (i == 5) strategy_exit("X", "L", kNa, 95.0, kNa, kNa, kNa, 100.0, "");
    }

    void revive(int i, double stop, int reversal_bar) {
        if (i == 0) {
            strategy_entry("S", false);
            strategy_exit("X", "S", kNa, stop, kNa, kNa, kNa, 100.0, "");
        }
        if (i == reversal_bar) strategy_entry("L", true);
    }

    // Two-leg brackets per cycle: a leg's fill cancels its sibling from inside
    // the receipt read. Every third cycle the entry is a far limit that is
    // cancelled while its bracket still waits for it.
    void brackets(int i, const Bar& bar) {
        const int phase = i % 6;
        const bool far = (i / 6) % 3 == 2;
        if (phase == 0) {
            if (far) strategy_entry("B", true, bar.close - 5.0);
            else strategy_entry("B", true);
            strategy_exit("tp", "B", bar.close + 0.75, bar.close - 1.5);
        }
        if (phase == 3 && far) strategy_cancel("B");
        if (phase == 5) strategy_close_all();
    }

    // Entry pairs in a cancel group (the first fill cancels its sibling) and
    // in a reduce group, and raw order pairs in the same kind of group: the
    // reduce pair's 1-unit fill reduces its 3-unit sibling.
    void groups(int i, const Bar& bar) {
        const int phase = i % 8;
        const bool reduce = (i / 8) % 2 == 1;
        const char* group = reduce ? "r" : "g";
        const int type = reduce ? 2 : 1;
        if (phase == 1) {
            strategy_entry("A", true, bar.close - 0.25, kNa, kNa, {}, group, type);
            strategy_entry("B", true, bar.close - 0.75, kNa, kNa, {}, group, type);
        }
        if (phase == 3) {
            strategy_order("o1", false, 1, bar.close + 0.5, kNa, "og", type);
            strategy_order("o2", false, 3, bar.close + 1.0, kNa, "og", type);
        }
        if (phase == 6) strategy_close_all();
    }

    // Stop-limit entries that activate and fill, or activate and wait.
    void stop_limit(int i, const Bar& bar) {
        const int phase = i % 5;
        if (phase == 0) strategy_entry("SL", true, bar.close + 0.25, bar.close + 0.5);
        if (phase == 2) strategy_order("SO", false, 1, bar.close - 0.75, bar.close - 0.25);
        if (phase == 4) {
            strategy_cancel_all();
            strategy_close_all();
        }
    }

    void quiet(int i) {
        if (i == 1) strategy_entry("Q", true);
        if (i == 3) strategy_close("Q");
    }

    Scenario scenario_;
};

struct Trade {
    std::int64_t entry_time;
    std::int64_t exit_time;
    double entry_price;
    double exit_price;
    double qty;
    int open_at_end;
};

struct Observed {
    std::vector<std::uint64_t> rows;
    std::vector<std::uint64_t> at_bar;
    std::vector<std::uint64_t> folded;
    std::uint64_t final_hash = 0;
    std::vector<Trade> trades;
};

void run(WitnessHost& host, Scenario scenario, bool magnifier) {
    const auto bars = feed(scenario);
    if (magnifier) {
        host.run(bars.data(), static_cast<int>(bars.size()), "", "", true, 4,
                 MagnifierDistribution::ENDPOINTS);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()));
    }
    CHECK(host.last_error().empty());
}

Observed observe(Scenario scenario, bool magnifier) {
    WitnessHost host(scenario);
    run(host, scenario, magnifier);
    Observed out;
    ReportC report{};
    host.fill_report(&report);
    for (std::int64_t i = 0; i < report.broker_state_hash_len; ++i)
        out.rows.push_back(report.broker_state_hash[i]);
    for (int i = 0; i < report.trades_len; ++i) {
        const TradeC& t = report.trades[i];
        out.trades.push_back({t.entry_time, t.exit_time, t.entry_price, t.exit_price,
                              t.qty, t.open_at_end});
    }
    BacktestEngine::free_report(&report);
    out.final_hash = host.broker_state_hash();
    out.at_bar = host.at_bar;
    out.folded = host.folded;
    return out;
}

#ifdef PINEFORGE_P4_HARVEST
constexpr Scenario kScenarios[] = {Scenario::Declined, Scenario::Revive, Scenario::Cascade,
                                   Scenario::Brackets, Scenario::Groups, Scenario::StopLimit,
                                   Scenario::Quiet};

void emit_list(const char* symbol, const char* suffix, const std::vector<std::uint64_t>& values) {
    std::printf("constexpr std::uint64_t k%s_%s[] = {", symbol, suffix);
    for (std::size_t i = 0; i < values.size(); ++i)
        std::printf("%s%lluull,", i % 4 == 0 ? "\n    " : " ",
                    static_cast<unsigned long long>(values[i]));
    std::printf("\n};\n");
}

void emit(Scenario scenario, bool magnifier, const Observed& got) {
    char symbol[32];
    std::snprintf(symbol, sizeof symbol, "%s%s", name_of(scenario), magnifier ? "Mag" : "");
    emit_list(symbol, "rows", got.rows);
    emit_list(symbol, "at_bar", got.at_bar);
    emit_list(symbol, "folded", got.folded);
    std::printf("constexpr std::uint64_t k%s_final = %lluull;\n", symbol,
                static_cast<unsigned long long>(got.final_hash));
    std::printf("constexpr Trade k%s_trades[] = {\n", symbol);
    for (const auto& t : got.trades)
        std::printf("    {%lldLL, %lldLL, %.17g, %.17g, %.17g, %d},\n",
                    static_cast<long long>(t.entry_time), static_cast<long long>(t.exit_time),
                    t.entry_price, t.exit_price, t.qty, t.open_at_end);
    if (got.trades.empty()) std::printf("    {0, 0, 0, 0, 0, -1},\n");
    std::printf("};\n\n");
}
#else
// ── Pinned data (see the provenance note at the top of this file) ───────
// expectation corrected (was the rows and final hashes of all 14 scenarios before the merged risk changes, now this tree's harvest), because those changes move the broker-state hash rows, as c0646995 and 1883e601 re-pinned them in the recording-hash witness; the first-bar cap check moves none of them
// expectation corrected (the rows and final hashes of all 14 scenarios, now this tree's own harvest); receipt cursors, folds and trades did not move
// P4_PINNED_DATA_BEGIN
// expectation corrected (kDeclined_rows, 10 of 10 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   4285364442943983342ull -> 12856094836591424249ull
//   5064739043285013209ull -> 15504820197192426484ull
//   14226248201720924480ull -> 12871041340945864317ull
//   11756561249042112686ull -> 6809266845148365019ull
//   7502546032116966765ull -> 900047953638327288ull
//   9343248170671305998ull -> 14709301641892358505ull
//   16170761826422571350ull -> 574399613681696145ull
//   17156268346509373136ull -> 12574080240533717359ull
//   7683160624530869717ull -> 6097535005695266030ull
//   1667123404342696863ull -> 1945621519056434088ull
// expectation corrected (v19-E, kDeclined_rows, 10 of 10 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   12856094836591424249ull -> 10471252865781374815ull
//   15504820197192426484ull -> 7671906297724115341ull
//   12871041340945864317ull -> 2234871632290885580ull
//   6809266845148365019ull -> 11660583350044382565ull
//   900047953638327288ull -> 10795645000653949847ull
//   14709301641892358505ull -> 3876877678934974053ull
//   574399613681696145ull -> 8953460019459984272ull
//   12574080240533717359ull -> 901832621209212828ull
//   6097535005695266030ull -> 13528996515355458594ull
//   1945621519056434088ull -> 9684931586165891051ull
// expectation corrected (v19-D, kDeclined_rows, 4 of 10 values), because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); the receipt bars, folded counts and trades did not move; harvested with the TU's own switch on this tree (r5/v19-d):
//   8953460019459984272ull -> 5719519402935312619ull
//   901832621209212828ull -> 15813806343021779355ull
//   13528996515355458594ull -> 3478712054363587307ull
//   9684931586165891051ull -> 8064893742935713930ull
// expectation corrected (V19-FIX, kDeclined_rows, 10 of 10 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   10471252865781374815ull -> 16367413721785097631ull
//   7671906297724115341ull -> 8673411908040166317ull
//   2234871632290885580ull -> 711509299982175852ull
//   11660583350044382565ull -> 7197939734931235205ull
//   10795645000653949847ull -> 7029670217763137463ull
//   3876877678934974053ull -> 3635687300847380421ull
//   5719519402935312619ull -> 16534761561291369739ull
//   15813806343021779355ull -> 10876124900683281275ull
//   3478712054363587307ull -> 10020927749345911019ull
//   8064893742935713930ull -> 8691527508212156618ull
// expectation corrected (INT26 v19 hash re-pin, kDeclined_rows, 10 of 10 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   16367413721785097631ull -> 10078075251929413260ull [H-THIN]
//   8673411908040166317ull -> 9021013497480718974ull [H-THIN]
//   711509299982175852ull -> 5211498519342463915ull [H-THIN]
//   7197939734931235205ull -> 8693678377712780894ull [H-THIN]
//   7029670217763137463ull -> 3263497715304832018ull [H-THIN]
//   3635687300847380421ull -> 4887532512140189270ull [H-THIN]
//   16534761561291369739ull -> 3474228148466484630ull [H-THIN]
//   10876124900683281275ull -> 8939974732258322358ull [H-THIN]
//   10020927749345911019ull -> 2229197510643109192ull [H-THIN]
//   8691527508212156618ull -> 5373392566564228697ull [H-THIN]
// INT28 re-harvested it once on the integrated tree (main 962960b3 and the
// wave-J picks) with PINEFORGE_P4_HARVEST; the same harvest against main
// reproduces every old value. The Revive, Groups and StopLimit scenarios move
// (Groups and StopLimit magnifier off and on). Each moved declaration, with
// the lines of it that move and the pick(s) at whose boundary they moved (a
// harvest at every pick; an instrumented copy of the adapter, scratch only,
// shows each pick's rule firing in the scenario on the final tree):
//   kGroupsMag_at_bar: 15 of 20 lines [R1-CONSOLIDATE R-A; W8A R-B]
//   kGroupsMag_final: 1 of 1 lines [R1-CONSOLIDATE R-A; W8A R-B]
//   kGroupsMag_folded: 31 of 41 lines [R1-CONSOLIDATE R-A; W8A R-B]
//   kGroupsMag_rows: 8 of 10 lines [R1-CONSOLIDATE R-A; W3B F02 first id; W3B F02 ledger booking; W8A R-B]
//   kGroupsMag_trades: 3 of 9 lines [R1-CONSOLIDATE R-A]
//   kGroups_at_bar: 15 of 20 lines [R1-CONSOLIDATE R-A; W8A R-B]
//   kGroups_final: 1 of 1 lines [R1-CONSOLIDATE R-A; W8A R-B]
//   kGroups_folded: 31 of 41 lines [R1-CONSOLIDATE R-A; W8A R-B]
//   kGroups_rows: 8 of 10 lines [R1-CONSOLIDATE R-A; W3B F02 first id; W3B F02 ledger booking; W8A R-B]
//   kGroups_trades: 3 of 9 lines [R1-CONSOLIDATE R-A]
//   kRevive_rows: 1 of 2 lines [W3B F02 ledger booking]
//   kStopLimitMag_rows: 5 of 10 lines [W3B F02 ledger booking]
//   kStopLimit_rows: 5 of 10 lines [W3B F02 ledger booking]
// Lane TAIL-H re-harvested it once on its tree (engine 9e6196ca and the
// lane's commits) with PINEFORGE_P4_HARVEST: the harvest on the lane's rule-PS commit
// reproduces every old value and the one on its rule-PK commit every new
// one, so each move is rule PK's (a margin call hands the position it leaves
// to the exits in their queue order again, tests/fixtures/exit_reservation);
// no trade moves. Each moved declaration, with the lines of it that move:
//   kCascadeMag_final: 1 of 1 lines [TAIL-H PK]
//   kCascadeMag_rows: 1 of 2 lines [TAIL-H PK]
//   kCascade_final: 1 of 1 lines [TAIL-H PK]
//   kCascade_rows: 2 of 2 lines [TAIL-H PK]
//   kRevive_final: 1 of 1 lines [TAIL-H PK]
//   kRevive_rows: 2 of 2 lines [TAIL-H PK]
// expectation corrected (WIN-CX exit-scratch re-pin, kDeclined_rows, 10 of 10 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   10078075251929413260ull -> 6797011091729386830ull
//   9021013497480718974ull -> 8240683437275527321ull
//   5211498519342463915ull -> 7767941781842194934ull
//   8693678377712780894ull -> 17847356192967561401ull
//   3263497715304832018ull -> 2750730543194658765ull
//   4887532512140189270ull -> 12863858921982103553ull
//   3474228148466484630ull -> 7013757835415619567ull
//   8939974732258322358ull -> 17730953158643942173ull
//   2229197510643109192ull -> 1855352252184888065ull
//   5373392566564228697ull -> 1962114979484700840ull
// expectation corrected (state-hash re-pin on the new base): the rows and final of the 14
// scenarios below are re-harvested with PINEFORGE_P4_HARVEST (the Quiet and QuietMag finals
// do not move); at_bar, folded and trades are unchanged.
constexpr std::uint64_t kDeclined_rows[] = {
    13504710546554495209ull, 9044390802774369978ull, 2741628955118601063ull, 16172973688264950509ull,
    7242484693912464097ull, 5923853781869502420ull, 9166583595748235401ull, 17410219979956740000ull,
    3295054421432881292ull, 7357461430149835205ull,
};
constexpr std::uint64_t kDeclined_at_bar[] = {
    4ull, 0ull, 12ull, 9ull,
    25ull, 24ull, 30ull, 24ull,
    35ull, 24ull, 40ull, 24ull,
    51ull, 49ull, 56ull, 49ull,
    61ull, 49ull, 66ull, 49ull,
};
constexpr std::uint64_t kDeclined_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    12ull, 9ull, 12ull, 9ull,
    25ull, 24ull, 25ull, 24ull,
    30ull, 24ull, 30ull, 24ull,
    35ull, 24ull, 35ull, 24ull,
    40ull, 24ull, 40ull, 24ull,
    51ull, 49ull, 51ull, 49ull,
    56ull, 49ull, 56ull, 49ull,
    61ull, 49ull, 61ull, 49ull,
    66ull, 49ull, 66ull, 49ull,
    66ull, 49ull,
};
// expectation corrected: kDeclined_final 1667123404342696863ull -> 1945621519056434088ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kDeclined_final 1945621519056434088ull -> 9684931586165891051ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (v19-D): kDeclined_final 9684931586165891051ull -> 8064893742935713930ull, because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); the receipt bars, folded counts and trades did not move; harvested with the TU's own switch on this tree (r5/v19-d).
// expectation corrected (V19-FIX): kDeclined_final 8064893742935713930ull -> 8691527508212156618ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kDeclined_final 8691527508212156618ull -> 5373392566564228697ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kDeclined_final 5373392566564228697ull -> 1962114979484700840ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kDeclined_final = 7357461430149835205ull;
constexpr Trade kDeclined_trades[] = {
    {1736121660000LL, 1736121960000LL, 100, 95, 100, 0},
};

// expectation corrected (kDeclinedMag_rows, 10 of 10 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   15827241547792344980ull -> 10227556164608664435ull
//   1131814333350244112ull -> 11630941325891769145ull
//   16157453329770597182ull -> 326800047495894143ull
//   13919762176745114404ull -> 3352632544817927005ull
//   9610884682524537723ull -> 9294351867547610146ull
//   16385497926780059888ull -> 11698155525352128255ull
//   11525863595680394547ull -> 4240970670313875044ull
//   1510992411965426849ull -> 12199814834755962046ull
//   14098169462848375672ull -> 14521223441703630547ull
//   16277588925252464314ull -> 6442860896266831741ull
// expectation corrected (v19-E, kDeclinedMag_rows, 10 of 10 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   10227556164608664435ull -> 2386459447381651821ull
//   11630941325891769145ull -> 6021168500418484266ull
//   326800047495894143ull -> 16446546055123594696ull
//   3352632544817927005ull -> 9282458332898651101ull
//   9294351867547610146ull -> 15456921776568509967ull
//   11698155525352128255ull -> 9589349023649693661ull
//   4240970670313875044ull -> 17301692639624276039ull
//   12199814834755962046ull -> 13176393922301188696ull
//   14521223441703630547ull -> 5693363764903822630ull
//   6442860896266831741ull -> 13182614947071830947ull
// expectation corrected (v19-D, kDeclinedMag_rows, 4 of 10 values), because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); the receipt bars, folded counts and trades did not move; harvested with the TU's own switch on this tree (r5/v19-d):
//   17301692639624276039ull -> 12629404118906576790ull
//   13176393922301188696ull -> 11561237993722196187ull
//   5693363764903822630ull -> 8752407783783115299ull
//   13182614947071830947ull -> 13196624524101047406ull
// expectation corrected (V19-FIX, kDeclinedMag_rows, 10 of 10 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   2386459447381651821ull -> 17043975752116642733ull
//   6021168500418484266ull -> 10606185829452660874ull
//   16446546055123594696ull -> 15448675564357825832ull
//   9282458332898651101ull -> 15175044830743125885ull
//   15456921776568509967ull -> 6450443484594143151ull
//   9589349023649693661ull -> 2398923910778006973ull
//   12629404118906576790ull -> 8459031541244945398ull
//   11561237993722196187ull -> 1773947867498079483ull
//   8752407783783115299ull -> 15294623478765439011ull
//   13196624524101047406ull -> 483092226467101870ull
// expectation corrected (INT26 v19 hash re-pin, kDeclinedMag_rows, 10 of 10 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   17043975752116642733ull -> 16782433437025871990ull [H-THIN]
//   10606185829452660874ull -> 1222497984017113931ull [H-THIN]
//   15448675564357825832ull -> 13459087267571170739ull [H-THIN]
//   15175044830743125885ull -> 9516889388168741832ull [H-THIN]
//   6450443484594143151ull -> 7518654345809068380ull [H-THIN]
//   2398923910778006973ull -> 11893247087917015032ull [H-THIN]
//   8459031541244945398ull -> 12055886405220663097ull [H-THIN]
//   1773947867498079483ull -> 10055241910018728642ull [H-THIN]
//   15294623478765439011ull -> 12275394792888174860ull [H-THIN]
//   483092226467101870ull -> 9368999989622318001ull [H-THIN]
// expectation corrected (WIN-CX exit-scratch re-pin, kDeclinedMag_rows, 10 of 10 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   16782433437025871990ull -> 12582031090458355140ull
//   1222497984017113931ull -> 6555551681669374670ull
//   13459087267571170739ull -> 11645660677240960462ull
//   9516889388168741832ull -> 9983923380509615697ull
//   7518654345809068380ull -> 2276839724699205285ull
//   11893247087917015032ull -> 1421077138253805109ull
//   12055886405220663097ull -> 12036532009209810818ull
//   10055241910018728642ull -> 12829822331235872717ull
//   12275394792888174860ull -> 16385677313281953225ull
//   9368999989622318001ull -> 11061125485236541516ull
constexpr std::uint64_t kDeclinedMag_rows[] = {
    11802526994259195115ull, 8151569402951770139ull, 13535131602557437979ull, 6004577174173498687ull,
    4930525672522004323ull, 10174045040605431542ull, 285600653712972546ull, 4571742161042822116ull,
    4929468789158405768ull, 15490807870412689117ull,
};
constexpr std::uint64_t kDeclinedMag_at_bar[] = {
    4ull, 0ull, 12ull, 0ull,
    25ull, 0ull, 30ull, 0ull,
    35ull, 0ull, 40ull, 0ull,
    51ull, 0ull, 56ull, 0ull,
    61ull, 0ull, 66ull, 0ull,
};
constexpr std::uint64_t kDeclinedMag_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    12ull, 0ull, 12ull, 0ull,
    25ull, 0ull, 25ull, 0ull,
    30ull, 0ull, 30ull, 0ull,
    35ull, 0ull, 35ull, 0ull,
    40ull, 0ull, 40ull, 0ull,
    51ull, 0ull, 51ull, 0ull,
    56ull, 0ull, 56ull, 0ull,
    61ull, 0ull, 61ull, 0ull,
    66ull, 0ull, 66ull, 0ull,
    66ull, 0ull,
};
// expectation corrected: kDeclinedMag_final 16277588925252464314ull -> 6442860896266831741ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kDeclinedMag_final 6442860896266831741ull -> 13182614947071830947ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (v19-D): kDeclinedMag_final 13182614947071830947ull -> 13196624524101047406ull, because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); the receipt bars, folded counts and trades did not move; harvested with the TU's own switch on this tree (r5/v19-d).
// expectation corrected (V19-FIX): kDeclinedMag_final 13196624524101047406ull -> 483092226467101870ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kDeclinedMag_final 483092226467101870ull -> 9368999989622318001ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kDeclinedMag_final 9368999989622318001ull -> 11061125485236541516ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kDeclinedMag_final = 15490807870412689117ull;
constexpr Trade kDeclinedMag_trades[] = {
    {1736121660000LL, 1736121960000LL, 100, 95, 100, 0},
};

// expectation corrected (kRevive_rows, 7 of 7 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   6350627700968043432ull -> 1794454665367904989ull
//   7893630477953678062ull -> 14476946673840322155ull
//   6286632809044419740ull -> 2878533217182850259ull
//   11489615726470058275ull -> 9087455859320809103ull
//   5071096704365483852ull -> 9246256503314484488ull
//   10124416207050257042ull -> 7573510687443965598ull
//   3480095526769689953ull -> 18153826259251315829ull
// expectation corrected (v19-E, kRevive_rows, 7 of 7 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   1794454665367904989ull -> 11381905052979082886ull
//   14476946673840322155ull -> 7711150994119040374ull
//   2878533217182850259ull -> 12033590382836458311ull
//   9087455859320809103ull -> 11344228619804537871ull
//   9246256503314484488ull -> 8695591448261818412ull
//   7573510687443965598ull -> 15937329709211664256ull
//   18153826259251315829ull -> 10634995016395674704ull
// expectation corrected (V19-FIX, kRevive_rows, 7 of 7 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   11381905052979082886ull -> 13340112391979823686ull
//   7711150994119040374ull -> 3080039388426713206ull
//   12033590382836458311ull -> 7902869859755540775ull
//   11344228619804537871ull -> 18430037521897822255ull
//   8695591448261818412ull -> 8604888200074309324ull
//   15937329709211664256ull -> 10980118139031631968ull
//   10634995016395674704ull -> 17030525150602589392ull
// expectation corrected (INT26 v19 hash re-pin, kRevive_rows, 7 of 7 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   13340112391979823686ull -> 13853830474015623389ull [H-THIN]
//   3080039388426713206ull -> 4728749920725358539ull [H-THIN]
//   7902869859755540775ull -> 4849688479110990770ull [H-THIN]
//   18430037521897822255ull -> 16929648573929730497ull [H-THIN]
//   8604888200074309324ull -> 1041650372773372953ull [H-THIN]
//   10980118139031631968ull -> 5462196043591698097ull [H-THIN]
//   17030525150602589392ull -> 2747991239711285631ull [H-THIN]
// expectation corrected (WIN-CX exit-scratch re-pin, kRevive_rows, 7 of 7 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   13853830474015623389ull -> 1573347158885697609ull
//   4728749920725358539ull -> 2532923990365454335ull
//   4849688479110990770ull -> 18127134004638296210ull
//   4831482014707956691ull -> 8968554837376960287ull
//   15276408895277444338ull -> 3620057028999997834ull
//   16811442900876555878ull -> 5992408455203285841ull
//   7978209211941437796ull -> 8156441728385706581ull
constexpr std::uint64_t kRevive_rows[] = {
    17928268724501753907ull, 8450149676189674964ull, 2526261390777020827ull, 8003430547017373971ull,
    15021199420936740274ull, 6154593148490872452ull, 3414169365089293336ull,
};
constexpr std::uint64_t kRevive_at_bar[] = {
    4ull, 0ull, 15ull, 10ull,
    20ull, 10ull, 33ull, 31ull,
    42ull, 40ull, 47ull, 40ull,
    52ull, 40ull,
};
constexpr std::uint64_t kRevive_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    15ull, 10ull, 15ull, 10ull,
    20ull, 10ull, 20ull, 10ull,
    33ull, 31ull, 33ull, 31ull,
    42ull, 40ull, 42ull, 40ull,
    47ull, 40ull, 47ull, 40ull,
    52ull, 40ull, 52ull, 40ull,
    52ull, 40ull,
};
// expectation corrected: kRevive_final 3480095526769689953ull -> 18153826259251315829ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kRevive_final 18153826259251315829ull -> 10634995016395674704ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kRevive_final 10634995016395674704ull -> 17030525150602589392ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kRevive_final 17030525150602589392ull -> 2747991239711285631ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (TAIL-H PK): kRevive_final 2747991239711285631ull -> 7978209211941437796ull, because lane TAIL-H's rule PK re-reserves the exits in queue order against the position a margin call leaves (reconcile_exit_reservations_after_margin); old values are the harvest on the lane's rule-PS commit, new ones on its rule-PK commit; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kRevive_final 7978209211941437796ull -> 8156441728385706581ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kRevive_final = 3414169365089293336ull;
constexpr Trade kRevive_trades[] = {
    // Derived from rule 21b (machine play): the margin call closes 4 × floor(missing / (price × rate) / step) steps; the revived stop closes what remains.
    {1736121660000LL, 1736121780000LL, 100, 170, 47.058800000000005, 0},
    {1736121660000LL, 1736121840000LL, 100, 180, 52.941200000000002, 0},
};

// expectation corrected (kReviveMag_rows, 7 of 7 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   1579493378216782912ull -> 2770150853214632885ull
//   7511772062963861370ull -> 16577007729574383531ull
//   15379415014274107418ull -> 16612140979422814293ull
//   16105510747798700943ull -> 14269512506830746276ull
//   11290395518254980142ull -> 9108172091352313389ull
//   1443155722669931577ull -> 13205705026122939030ull
//   11170248427254383026ull -> 11245820422146263909ull
// expectation corrected (v19-E, kReviveMag_rows, 7 of 7 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   2770150853214632885ull -> 14608739080977528633ull
//   16577007729574383531ull -> 3414911638394215429ull
//   16612140979422814293ull -> 13152262788765868075ull
//   14269512506830746276ull -> 9127833906595294915ull
//   9108172091352313389ull -> 9719574618747977040ull
//   13205705026122939030ull -> 16705937982676897010ull
//   11245820422146263909ull -> 403749858405626294ull
// expectation corrected (V19-FIX, kReviveMag_rows, 7 of 7 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   14608739080977528633ull -> 9323387230543354105ull
//   3414911638394215429ull -> 17230544106411439877ull
//   13152262788765868075ull -> 8558481171000670347ull
//   9127833906595294915ull -> 11778096795536835427ull
//   9719574618747977040ull -> 6288134072033682736ull
//   16705937982676897010ull -> 5799450267550970898ull
//   403749858405626294ull -> 16015312550992593014ull
// expectation corrected (INT26 v19 hash re-pin, kReviveMag_rows, 7 of 7 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   9323387230543354105ull -> 832728159842300632ull [H-THIN]
//   17230544106411439877ull -> 10054388176425177056ull [H-THIN]
//   8558481171000670347ull -> 18222497838575167482ull [H-THIN]
//   11778096795536835427ull -> 7009173660391284590ull [H-THIN]
//   6288134072033682736ull -> 13277765918702967861ull [H-THIN]
//   5799450267550970898ull -> 6034130187223021955ull [H-THIN]
//   16015312550992593014ull -> 9402276759429607197ull [H-THIN]
// expectation corrected (WIN-CX exit-scratch re-pin, kReviveMag_rows, 7 of 7 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   832728159842300632ull -> 10315209804891310748ull
//   10054388176425177056ull -> 5050850639242126844ull
//   18222497838575167482ull -> 12408701663879765594ull
//   7009173660391284590ull -> 10130454045669802474ull
//   13277765918702967861ull -> 2302079035337163247ull
//   6034130187223021955ull -> 13751863590261473892ull
//   9402276759429607197ull -> 17062560938029905380ull
constexpr std::uint64_t kReviveMag_rows[] = {
    4103061464620056782ull, 8423203892334626383ull, 10980375994119580619ull, 4255044542805196127ull,
    2797464453950493962ull, 1837201469847995237ull, 11842303038970004765ull,
};
constexpr std::uint64_t kReviveMag_at_bar[] = {
    4ull, 0ull, 15ull, 0ull,
    20ull, 0ull, 28ull, 0ull,
    40ull, 0ull, 45ull, 0ull,
    50ull, 0ull,
};
constexpr std::uint64_t kReviveMag_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    15ull, 0ull, 15ull, 0ull,
    20ull, 0ull, 20ull, 0ull,
    28ull, 0ull, 28ull, 0ull,
    40ull, 0ull, 40ull, 0ull,
    45ull, 0ull, 45ull, 0ull,
    50ull, 0ull, 50ull, 0ull,
    50ull, 0ull,
};
// expectation corrected: kReviveMag_final 11170248427254383026ull -> 11245820422146263909ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kReviveMag_final 11245820422146263909ull -> 403749858405626294ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kReviveMag_final 403749858405626294ull -> 16015312550992593014ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kReviveMag_final 16015312550992593014ull -> 9402276759429607197ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kReviveMag_final 9402276759429607197ull -> 17062560938029905380ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kReviveMag_final = 11842303038970004765ull;
constexpr Trade kReviveMag_trades[] = {
    // No TradingView reading covers the spike's margin cut and revived stop with the magnifier on but no finer bars; probe row.
    {1736121660000LL, 1736121840000LL, 100, 175, 100, 0},
};

// expectation corrected (kCascade_rows, 7 of 7 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   11803825725282039008ull -> 14201675796734872109ull
//   11121191306941517363ull -> 14883226082450713864ull
//   3178279434697480731ull -> 9210413751886863980ull
//   7425460857334141232ull -> 5088729369761968278ull
//   8350079040744008319ull -> 16254425278702601285ull
//   9723365308680356972ull -> 12056339472046727078ull
//   17244746764465919736ull -> 5566037634063544638ull
// expectation corrected (v19-E, kCascade_rows, 7 of 7 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   14201675796734872109ull -> 7093386270889089222ull
//   14883226082450713864ull -> 18110309630310117569ull
//   9210413751886863980ull -> 6621058774966980276ull
//   5088729369761968278ull -> 8896173852282142540ull
//   16254425278702601285ull -> 10109285908224112591ull
//   12056339472046727078ull -> 10060812652362367792ull
//   5566037634063544638ull -> 12854015805238324476ull
// expectation corrected (V19-FIX, kCascade_rows, 7 of 7 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   7093386270889089222ull -> 551096499902803590ull
//   18110309630310117569ull -> 6515737401085179265ull
//   6621058774966980276ull -> 13117702113570278612ull
//   8896173852282142540ull -> 1257083709566184300ull
//   10109285908224112591ull -> 1236032771344307983ull
//   10060812652362367792ull -> 17545089905645669552ull
//   12854015805238324476ull -> 11022588141404321180ull
// expectation corrected (INT26 v19 hash re-pin, kCascade_rows, 7 of 7 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   551096499902803590ull -> 11665685740161685773ull [H-THIN]
//   6515737401085179265ull -> 6762973723098471536ull [H-THIN]
//   13117702113570278612ull -> 13194180830256499995ull [H-THIN]
//   1257083709566184300ull -> 5915515851064168701ull [H-THIN]
//   1236032771344307983ull -> 14468652264495611008ull [H-THIN]
//   17545089905645669552ull -> 4582123328933630207ull [H-THIN]
//   11022588141404321180ull -> 16894420136553841491ull [H-THIN]
// expectation corrected (WIN-CX exit-scratch re-pin, kCascade_rows, 7 of 7 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   11665685740161685773ull -> 8401687671430011353ull
//   6762973723098471536ull -> 9393569603013214820ull
//   13194180830256499995ull -> 7627269194517004347ull
//   454330934550897406ull -> 17869777312803738083ull
//   12886664947334639359ull -> 13841713743546878132ull
//   8630709732198934332ull -> 9947162488455115659ull
//   4624298573885067080ull -> 16163339896069981627ull
constexpr std::uint64_t kCascade_rows[] = {
    15261789557622520779ull, 7525749244830517932ull, 595691116413500818ull, 14923243828532607391ull,
    15019449283311118142ull, 2815977112986804321ull, 7508701803590992357ull,
};
constexpr std::uint64_t kCascade_at_bar[] = {
    4ull, 0ull, 15ull, 10ull,
    23ull, 20ull, 43ull, 40ull,
    48ull, 40ull, 53ull, 40ull,
    58ull, 40ull,
};
constexpr std::uint64_t kCascade_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    15ull, 10ull, 15ull, 10ull,
    23ull, 20ull, 23ull, 20ull,
    43ull, 40ull, 43ull, 40ull,
    48ull, 40ull, 48ull, 40ull,
    53ull, 40ull, 53ull, 40ull,
    58ull, 40ull, 58ull, 40ull,
    58ull, 40ull,
};
// expectation corrected: kCascade_final 17244746764465919736ull -> 5566037634063544638ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kCascade_final 5566037634063544638ull -> 12854015805238324476ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kCascade_final 12854015805238324476ull -> 11022588141404321180ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kCascade_final 11022588141404321180ull -> 16894420136553841491ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (TAIL-H PK): kCascade_final 16894420136553841491ull -> 4624298573885067080ull, because lane TAIL-H's rule PK re-reserves the exits in queue order against the position a margin call leaves (reconcile_exit_reservations_after_margin); old values are the harvest on the lane's rule-PS commit, new ones on its rule-PK commit; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kCascade_final 4624298573885067080ull -> 16163339896069981627ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kCascade_final = 7508701803590992357ull;
constexpr Trade kCascade_trades[] = {
    // Derived from rule 21b (machine play): the margin call closes 4 × floor(missing / (price × rate) / step) steps; the revived stop closes what remains.
    {1736121660000LL, 1736121780000LL, 100, 170, 47.058800000000005, 0},
    {1736121660000LL, 1736121780000LL, 100, 170, 52.941200000000002, 0},
};

// expectation corrected (kCascadeMag_rows, 7 of 7 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   15795341388107798312ull -> 16943719637917289333ull
//   4633146533710855253ull -> 3033759523742299742ull
//   10768521223239694579ull -> 11349978307766473204ull
//   15472347828572140999ull -> 16332863668003752352ull
//   16884913969937812814ull -> 6423023268752600282ull
//   12305957632002004150ull -> 7685185556116772882ull
//   12442414818770313178ull -> 8438336155355340534ull
// expectation corrected (v19-E, kCascadeMag_rows, 7 of 7 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   16943719637917289333ull -> 4473825047915283433ull
//   3033759523742299742ull -> 227172169403486164ull
//   11349978307766473204ull -> 17659296469268981537ull
//   16332863668003752352ull -> 2132167081514435162ull
//   6423023268752600282ull -> 2820795946605591416ull
//   7685185556116772882ull -> 8320281576492738244ull
//   8438336155355340534ull -> 8969517760469763972ull
// expectation corrected (V19-FIX, kCascadeMag_rows, 7 of 7 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   4473825047915283433ull -> 15338041165786710953ull
//   227172169403486164ull -> 9326370104822563476ull
//   17659296469268981537ull -> 2546778736934085057ull
//   2132167081514435162ull -> 15492970885942622778ull
//   2820795946605591416ull -> 16758361987609330968ull
//   8320281576492738244ull -> 4624738216223074340ull
//   8969517760469763972ull -> 2074679355477699332ull
// expectation corrected (INT26 v19 hash re-pin, kCascadeMag_rows, 7 of 7 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   15338041165786710953ull -> 10293226467739870528ull [H-THIN]
//   9326370104822563476ull -> 15440279261765505431ull [H-THIN]
//   2546778736934085057ull -> 3033096808895778346ull [H-THIN]
//   15492970885942622778ull -> 8603410363956848503ull [H-THIN]
//   16758361987609330968ull -> 3716382050228218553ull [H-THIN]
//   4624738216223074340ull -> 15049237438778114557ull [H-THIN]
//   2074679355477699332ull -> 3591493413416270605ull [H-THIN]
// expectation corrected (WIN-CX exit-scratch re-pin, kCascadeMag_rows, 7 of 7 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   10293226467739870528ull -> 12138383448852423956ull
//   15440279261765505431ull -> 945825938617131363ull
//   3033096808895778346ull -> 10691165253131598282ull
//   8603410363956848503ull -> 12218531873934850947ull
//   9006302885784878072ull -> 15957679934623823812ull
//   6400213912453170356ull -> 10725566808541943208ull
//   4986583732974436248ull -> 11378242231419926908ull
constexpr std::uint64_t kCascadeMag_rows[] = {
    6880656791286210094ull, 8535673703372375635ull, 6983700869200901787ull, 9813261662326894741ull,
    7634532116973660456ull, 11502658891160976526ull, 12712837379969006038ull,
};
constexpr std::uint64_t kCascadeMag_at_bar[] = {
    4ull, 0ull, 15ull, 0ull,
    23ull, 0ull, 31ull, 0ull,
    48ull, 0ull, 53ull, 0ull,
    58ull, 0ull,
};
constexpr std::uint64_t kCascadeMag_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    15ull, 0ull, 15ull, 0ull,
    23ull, 0ull, 23ull, 0ull,
    31ull, 0ull, 31ull, 0ull,
    48ull, 0ull, 48ull, 0ull,
    53ull, 0ull, 53ull, 0ull,
    58ull, 0ull, 58ull, 0ull,
    58ull, 0ull,
};
// expectation corrected: kCascadeMag_final 12442414818770313178ull -> 8438336155355340534ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kCascadeMag_final 8438336155355340534ull -> 8969517760469763972ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kCascadeMag_final 8969517760469763972ull -> 2074679355477699332ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kCascadeMag_final 2074679355477699332ull -> 3591493413416270605ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (TAIL-H PK): kCascadeMag_final 3591493413416270605ull -> 4986583732974436248ull, because lane TAIL-H's rule PK re-reserves the exits in queue order against the position a margin call leaves (reconcile_exit_reservations_after_margin); old values are the harvest on the lane's rule-PS commit, new ones on its rule-PK commit; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kCascadeMag_final 4986583732974436248ull -> 11378242231419926908ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kCascadeMag_final = 12712837379969006038ull;
constexpr Trade kCascadeMag_trades[] = {
    // No TradingView reading covers which bar it exits on or which trade gets which part with the magnifier on; probe row.
    {1736121660000LL, 1736121840000LL, 100, 168, 19.047619047619047, 0},
    {1736121660000LL, 1736121840000LL, 100, 168, 80.952380952380949, 0},
};

// expectation corrected (kBrackets_rows, 40 of 40 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   14866027288923674590ull -> 15964723208263105807ull
//   16649853781238903429ull -> 18167170959488607721ull
//   13190095744217365753ull -> 16169761435293925477ull
//   10502269067036593532ull -> 12011658759925385000ull
//   18381143185443891561ull -> 10161593434535165421ull
//   1735915102031019572ull -> 17061908903949940064ull
//   10395586145912073704ull -> 17680583138796774976ull
//   2679523764946147230ull -> 12233693849697488992ull
//   18384433671636462098ull -> 11541888490153081288ull
//   18211235479487566787ull -> 6853463793584716081ull
//   18277897802945420404ull -> 13496246752569413642ull
//   17395674248469413919ull -> 2561324668713836543ull
//   13220479791033372227ull -> 395666586849707255ull
//   15569212298721506404ull -> 7620328467879252344ull
//   8779802303491361775ull -> 13393655897258609067ull
//   5372534098409924662ull -> 13072820731949733170ull
//   15552749709575985492ull -> 4115376090645326072ull
//   13902135963118532762ull -> 7558769655308128342ull
//   1437248562486350733ull -> 11099653503289572593ull
//   10518682552051823326ull -> 12349995993275513478ull
//   14625840823528391271ull -> 9853439019586956095ull
//   6916250278448210655ull -> 3124830029817120215ull
//   16347660827743144968ull -> 1789614075613897488ull
//   5193341365299488091ull -> 10656288234390810131ull
//   12591925847622054552ull -> 5815036086040214556ull
//   5455453127300802186ull -> 7611236857217259922ull
//   15337733870115412176ull -> 9955249106055794584ull
//   13393536876314999769ull -> 5050601228851247521ull
//   14506760582926131442ull -> 3158046515094860010ull
//   6398254635611204925ull -> 2178640860738556549ull
//   16786661275526125283ull -> 3640007144478631287ull
//   11680808028246450544ull -> 4700362308750533044ull
//   10881585127984591333ull -> 15601257983251237561ull
//   10699952175155992651ull -> 7859975024587756231ull
//   3957098159049250088ull -> 12688105520529228132ull
//   12537604784772314763ull -> 8429390325579926175ull
//   14032309735782374896ull -> 16099194608118513320ull
//   13456059580862079650ull -> 16414089404670494488ull
//   7207516763549747550ull -> 2984278679623361172ull
//   12275462523833622145ull -> 15408496303561531855ull
// expectation corrected (v19-E, kBrackets_rows, 40 of 40 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   15964723208263105807ull -> 4931640785442886345ull
//   18167170959488607721ull -> 17478909815634119236ull
//   16169761435293925477ull -> 15352487419733065212ull
//   12011658759925385000ull -> 12654730253382767814ull
//   10161593434535165421ull -> 189181168054283670ull
//   17061908903949940064ull -> 12777030162683706874ull
//   17680583138796774976ull -> 4366298018774171687ull
//   12233693849697488992ull -> 16302107181139381722ull
//   11541888490153081288ull -> 2490861395787358522ull
//   6853463793584716081ull -> 6163669939419568773ull
//   13496246752569413642ull -> 14839279797350066889ull
//   2561324668713836543ull -> 11327888575643522147ull
//   395666586849707255ull -> 13772309817367178166ull
//   7620328467879252344ull -> 11073935078124632822ull
//   13393655897258609067ull -> 6509820274401670617ull
//   13072820731949733170ull -> 12808134870016028653ull
//   4115376090645326072ull -> 12922818780252687683ull
//   7558769655308128342ull -> 5540434211183952058ull
//   11099653503289572593ull -> 17372884883543544148ull
//   12349995993275513478ull -> 4458440122004238600ull
//   9853439019586956095ull -> 4906307060214704524ull
//   3124830029817120215ull -> 539100643123332448ull
//   1789614075613897488ull -> 17897281496465220788ull
//   10656288234390810131ull -> 6899239783095585150ull
//   5815036086040214556ull -> 120086616464741494ull
//   7611236857217259922ull -> 2311613447022880607ull
//   9955249106055794584ull -> 16955448480744754862ull
//   5050601228851247521ull -> 1159311057332895795ull
//   3158046515094860010ull -> 3742824900740526962ull
//   2178640860738556549ull -> 17966647797995324035ull
//   3640007144478631287ull -> 5514998760284978445ull
//   4700362308750533044ull -> 6213880116988350109ull
//   15601257983251237561ull -> 7311426441934803793ull
//   7859975024587756231ull -> 4767957879114898923ull
//   12688105520529228132ull -> 17766099843733535304ull
//   8429390325579926175ull -> 7744375361093502469ull
//   16099194608118513320ull -> 1502110319718444822ull
//   16414089404670494488ull -> 9088484067275656470ull
//   2984278679623361172ull -> 11937924564662907819ull
//   15408496303561531855ull -> 7215366721055711217ull
// expectation corrected (v19-D, kBrackets_rows, 28 of 40 values), because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); the receipt bars, folded counts and trades did not move; harvested with the TU's own switch on this tree (r5/v19-d):
//   16302107181139381722ull -> 13567975051191501448ull
//   11073935078124632822ull -> 7176477766377336287ull
//   6509820274401670617ull -> 14704665947556605284ull
//   12808134870016028653ull -> 2349824741170149922ull
//   12922818780252687683ull -> 4447048162144867767ull
//   5540434211183952058ull -> 4383713959049933942ull
//   17372884883543544148ull -> 963865382596244388ull
//   4458440122004238600ull -> 8291728019901913574ull
//   4906307060214704524ull -> 11549289641401549142ull
//   539100643123332448ull -> 6197162411608442270ull
//   17897281496465220788ull -> 13970368985631889286ull
//   6899239783095585150ull -> 2244340637825718596ull
//   120086616464741494ull -> 4014491293609474968ull
//   2311613447022880607ull -> 17710204879557390911ull
//   16955448480744754862ull -> 4325432014176081106ull
//   1159311057332895795ull -> 5076958827136290263ull
//   3742824900740526962ull -> 16041380806474883206ull
//   17966647797995324035ull -> 7151463586388941655ull
//   5514998760284978445ull -> 12003189017867500329ull
//   6213880116988350109ull -> 13568581922318463703ull
//   7311426441934803793ull -> 17538111680233578939ull
//   4767957879114898923ull -> 1502260751703873765ull
//   17766099843733535304ull -> 501321500839750044ull
//   7744375361093502469ull -> 10369076632468418401ull
//   1502110319718444822ull -> 6084936684912175710ull
//   9088484067275656470ull -> 6753420119756311418ull
//   11937924564662907819ull -> 1593360149240348528ull
//   7215366721055711217ull -> 13709538166202381782ull
// expectation corrected (V19-FIX, kBrackets_rows, 40 of 40 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   4931640785442886345ull -> 16217277159719941353ull
//   17478909815634119236ull -> 8338318974496761540ull
//   15352487419733065212ull -> 4387288109901666172ull
//   12654730253382767814ull -> 17194843007024741926ull
//   189181168054283670ull -> 13764914223976981334ull
//   12777030162683706874ull -> 5165427215729956474ull
//   4366298018774171687ull -> 4634967915219578727ull
//   13567975051191501448ull -> 16692219291368299752ull
//   2490861395787358522ull -> 14748223541663733754ull
//   6163669939419568773ull -> 3456524395963272453ull
//   14839279797350066889ull -> 12434621022045497961ull
//   11327888575643522147ull -> 16335369385158554819ull
//   13772309817367178166ull -> 12991044494042544886ull
//   7176477766377336287ull -> 4973527342518025567ull
//   14704665947556605284ull -> 17883762509965744260ull
//   2349824741170149922ull -> 2061839802394366722ull
//   4447048162144867767ull -> 9666386366910181655ull
//   4383713959049933942ull -> 4436881865564527894ull
//   963865382596244388ull -> 16715420632714991716ull
//   8291728019901913574ull -> 1529353304450412038ull
//   11549289641401549142ull -> 1035717575522872886ull
//   6197162411608442270ull -> 16225013858806894718ull
//   13970368985631889286ull -> 8409169559076599494ull
//   2244340637825718596ull -> 9707763992756481156ull
//   4014491293609474968ull -> 2831826005880704344ull
//   17710204879557390911ull -> 17431835404196442687ull
//   4325432014176081106ull -> 9788230484951507538ull
//   5076958827136290263ull -> 13167836072962096695ull
//   16041380806474883206ull -> 9063096009681232646ull
//   7151463586388941655ull -> 5410108115990088215ull
//   12003189017867500329ull -> 13040426354353828713ull
//   13568581922318463703ull -> 14801076939233187415ull
//   17538111680233578939ull -> 16815914518686289691ull
//   1502260751703873765ull -> 2747558237080166725ull
//   501321500839750044ull -> 8660899489027983548ull
//   10369076632468418401ull -> 17102303971583026849ull
//   6084936684912175710ull -> 15533897202822525630ull
//   6753420119756311418ull -> 3654409746117594394ull
//   1593360149240348528ull -> 13081935113382965168ull
//   13709538166202381782ull -> 10127071882762265462ull
// expectation corrected (INT26 v19 hash re-pin, kBrackets_rows, 40 of 40 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   16217277159719941353ull -> 7500883169712558290ull [H-THIN]
//   8338318974496761540ull -> 11727648583129089083ull [H-THIN]
//   4387288109901666172ull -> 6413647876750793739ull [H-THIN]
//   17194843007024741926ull -> 16308656194518151033ull [H-THIN]
//   13764914223976981334ull -> 16727135511009534069ull [H-THIN]
//   5165427215729956474ull -> 6044943424043481425ull [H-THIN]
//   4634967915219578727ull -> 14841136291072554584ull [H-THIN]
//   16692219291368299752ull -> 1773096913540911661ull [H-THIN]
//   14748223541663733754ull -> 17033478288745263781ull [H-THIN]
//   3456524395963272453ull -> 17415237666140008114ull [H-THIN]
//   12434621022045497961ull -> 14903371499312557794ull [H-THIN]
//   16335369385158554819ull -> 1559388622250313888ull [H-THIN]
//   12991044494042544886ull -> 11339295434477982165ull [H-THIN]
//   4973527342518025567ull -> 5188816558658073040ull [H-THIN]
//   17883762509965744260ull -> 10562336006974642565ull [H-THIN]
//   2061839802394366722ull -> 9944319438386404069ull [H-THIN]
//   9666386366910181655ull -> 18087204908683637838ull [H-THIN]
//   4436881865564527894ull -> 6643491299232430087ull [H-THIN]
//   16715420632714991716ull -> 6148826652091198175ull [H-THIN]
//   1529353304450412038ull -> 4758323598983849211ull [H-THIN]
//   1035717575522872886ull -> 2642662310786859897ull [H-THIN]
//   16225013858806894718ull -> 595312524362424357ull [H-THIN]
//   8409169559076599494ull -> 14890548070825444249ull [H-THIN]
//   9707763992756481156ull -> 3533069104010016939ull [H-THIN]
//   2831826005880704344ull -> 1617991145468681997ull [H-THIN]
//   17431835404196442687ull -> 10622401576246976900ull [H-THIN]
//   9788230484951507538ull -> 8817393790173822955ull [H-THIN]
//   13167836072962096695ull -> 16364625047298717046ull [H-THIN]
//   9063096009681232646ull -> 14563367105470732551ull [H-THIN]
//   5410108115990088215ull -> 4971637099003501106ull [H-THIN]
//   13040426354353828713ull -> 7489452283312605238ull [H-THIN]
//   14801076939233187415ull -> 12683946654012290214ull [H-THIN]
//   16815914518686289691ull -> 17971398269388980488ull [H-THIN]
//   2747558237080166725ull -> 16748341084474510752ull [H-THIN]
//   8660899489027983548ull -> 824168580839598771ull [H-THIN]
//   17102303971583026849ull -> 17966172105988324718ull [H-THIN]
//   15533897202822525630ull -> 12921910347520578453ull [H-THIN]
//   3654409746117594394ull -> 10997125561879301907ull [H-THIN]
//   13081935113382965168ull -> 6586432521644155739ull [H-THIN]
//   10127071882762265462ull -> 5868434502871598073ull [H-THIN]
// expectation corrected (WIN-CX exit-scratch re-pin, kBrackets_rows, 40 of 40 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   7500883169712558290ull -> 11418241447272429776ull
//   11727648583129089083ull -> 11616917790082746190ull
//   6413647876750793739ull -> 8113593722897520321ull
//   16308656194518151033ull -> 12552037598255397013ull
//   16727135511009534069ull -> 15589390119483464115ull
//   6044943424043481425ull -> 2930631018681119295ull
//   14841136291072554584ull -> 2353035320925511725ull
//   1773096913540911661ull -> 14498985906781910149ull
//   17033478288745263781ull -> 3365385789167718913ull
//   17415237666140008114ull -> 14555867582064489866ull
//   14903371499312557794ull -> 1435155544583765254ull
//   1559388622250313888ull -> 16378366826064684374ull
//   11339295434477982165ull -> 9294944576143374239ull
//   5188816558658073040ull -> 1107022062084318174ull
//   10562336006974642565ull -> 8396041056842778575ull
//   9944319438386404069ull -> 8592852954930123635ull
//   18087204908683637838ull -> 13516512986056388076ull
//   6643491299232430087ull -> 6995059956146393733ull
//   6148826652091198175ull -> 13378618374371738553ull
//   4758323598983849211ull -> 13033497534940112416ull
//   2642662310786859897ull -> 4001063142867191157ull
//   595312524362424357ull -> 12317821309188739637ull
//   14890548070825444249ull -> 16046752906936673671ull
//   3533069104010016939ull -> 6123074483198929889ull
//   1617991145468681997ull -> 16276144929977076726ull
//   10622401576246976900ull -> 12560787253266794808ull
//   8817393790173822955ull -> 12293186448134053424ull
//   16364625047298717046ull -> 391979980059419931ull
//   14563367105470732551ull -> 10854501017827753860ull
//   4971637099003501106ull -> 8582930403363993777ull
//   7489452283312605238ull -> 3741462100946968182ull
//   12683946654012290214ull -> 5881078228975753514ull
//   17971398269388980488ull -> 13883836063323548360ull
//   16748341084474510752ull -> 14474813997961337884ull
//   824168580839598771ull -> 11424315922071361011ull
//   17966172105988324718ull -> 14495989241008066474ull
//   12921910347520578453ull -> 4204060795108015097ull
//   10997125561879301907ull -> 14916529330423122287ull
//   6586432521644155739ull -> 316329021468057703ull
//   5868434502871598073ull -> 12081555719902912753ull
constexpr std::uint64_t kBrackets_rows[] = {
    13992908934925988033ull, 16856349834323482403ull, 3509201683865837673ull, 16979657686114310153ull,
    5815211043210139851ull, 2471184404005872059ull, 4582708283235982280ull, 3826447800012428884ull,
    11316820642871220254ull, 15752688250746972593ull, 7751595417242413005ull, 14622024881720568116ull,
    13170576007236596143ull, 2228500527901533048ull, 12862244519775014817ull, 12243032781771320735ull,
    17867331683077593197ull, 14779395397881656712ull, 12379097996901835845ull, 6419446552276877872ull,
    6692464281266107800ull, 16490038376961971820ull, 7337216335689467238ull, 12358486112927558772ull,
    17269294945810673030ull, 10351321725852703948ull, 17873780733498445661ull, 3863218543242125770ull,
    8271327024463168625ull, 4012788329164202240ull, 11387718894759590998ull, 12935530283197905400ull,
    8440080575590460210ull, 14650814352480975284ull, 15581255421572298206ull, 1369555089561683255ull,
    16087364558967654153ull, 6891155111422509299ull, 7560854782701443257ull, 3723517454188996179ull,
};
constexpr std::uint64_t kBrackets_at_bar[] = {
    4ull, 0ull, 25ull, 20ull,
    29ull, 20ull, 34ull, 20ull,
    39ull, 20ull, 44ull, 20ull,
    49ull, 20ull, 63ull, 56ull,
    68ull, 56ull, 73ull, 56ull,
    78ull, 56ull, 90ull, 83ull,
    94ull, 83ull, 102ull, 83ull,
    107ull, 83ull, 112ull, 83ull,
    120ull, 117ull, 125ull, 117ull,
    130ull, 117ull, 151ull, 146ull,
    155ull, 146ull, 160ull, 146ull,
    165ull, 146ull, 170ull, 146ull,
    175ull, 146ull, 196ull, 191ull,
    200ull, 191ull, 205ull, 191ull,
    210ull, 191ull, 215ull, 191ull,
    220ull, 191ull, 228ull, 191ull,
    233ull, 191ull, 238ull, 191ull,
    246ull, 243ull, 251ull, 243ull,
    256ull, 243ull, 270ull, 263ull,
    275ull, 263ull, 288ull, 281ull,
};
constexpr std::uint64_t kBrackets_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    25ull, 20ull, 25ull, 20ull,
    29ull, 20ull, 29ull, 20ull,
    34ull, 20ull, 34ull, 20ull,
    39ull, 20ull, 39ull, 20ull,
    44ull, 20ull, 44ull, 20ull,
    49ull, 20ull, 49ull, 20ull,
    63ull, 56ull, 63ull, 56ull,
    68ull, 56ull, 68ull, 56ull,
    73ull, 56ull, 73ull, 56ull,
    78ull, 56ull, 78ull, 56ull,
    90ull, 83ull, 90ull, 83ull,
    94ull, 83ull, 94ull, 83ull,
    102ull, 83ull, 102ull, 83ull,
    107ull, 83ull, 107ull, 83ull,
    112ull, 83ull, 112ull, 83ull,
    120ull, 117ull, 120ull, 117ull,
    125ull, 117ull, 125ull, 117ull,
    130ull, 117ull, 130ull, 117ull,
    151ull, 146ull, 151ull, 146ull,
    155ull, 146ull, 155ull, 146ull,
    160ull, 146ull, 160ull, 146ull,
    165ull, 146ull, 165ull, 146ull,
    170ull, 146ull, 170ull, 146ull,
    175ull, 146ull, 175ull, 146ull,
    196ull, 191ull, 196ull, 191ull,
    200ull, 191ull, 200ull, 191ull,
    205ull, 191ull, 205ull, 191ull,
    210ull, 191ull, 210ull, 191ull,
    215ull, 191ull, 215ull, 191ull,
    220ull, 191ull, 220ull, 191ull,
    228ull, 191ull, 228ull, 191ull,
    233ull, 191ull, 233ull, 191ull,
    238ull, 191ull, 238ull, 191ull,
    246ull, 243ull, 246ull, 243ull,
    251ull, 243ull, 251ull, 243ull,
    256ull, 243ull, 256ull, 243ull,
    270ull, 263ull, 270ull, 263ull,
    275ull, 263ull, 275ull, 263ull,
    288ull, 281ull, 288ull, 281ull,
    288ull, 281ull,
};
// expectation corrected: kBrackets_final 12275462523833622145ull -> 15408496303561531855ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kBrackets_final 15408496303561531855ull -> 7215366721055711217ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (v19-D): kBrackets_final 7215366721055711217ull -> 13709538166202381782ull, because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); the receipt bars, folded counts and trades did not move; harvested with the TU's own switch on this tree (r5/v19-d).
// expectation corrected (V19-FIX): kBrackets_final 13709538166202381782ull -> 10127071882762265462ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kBrackets_final 10127071882762265462ull -> 5868434502871598073ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kBrackets_final 5868434502871598073ull -> 12081555719902912753ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kBrackets_final = 3723517454188996179ull;
constexpr Trade kBrackets_trades[] = {
    {1736121660000LL, 1736121660000LL, 100.75, 101, 2, 0},
    {1736122020000LL, 1736122260000LL, 100.75, 102, 2, 0},
    {1736122740000LL, 1736122740000LL, 101.75, 102, 2, 0},
    {1736123100000LL, 1736123100000LL, 100.75, 101, 2, 0},
    {1736123820000LL, 1736123940000LL, 101.75, 100.5, 2, 0},
};

// expectation corrected (kBracketsMag_rows, 40 of 40 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   14925296382428985648ull -> 2066977806072931245ull
//   7344905789884533150ull -> 16983144648714401210ull
//   16090565159374661598ull -> 15154732921304022786ull
//   11225360465726061199ull -> 7430506637177048339ull
//   4423772731596842302ull -> 6139822229162389754ull
//   1864118206373791711ull -> 16078416733277273651ull
//   16170709559648037869ull -> 12841894959897223357ull
//   481673215253245186ull -> 14191204585146456892ull
//   14209727281670483637ull -> 3622843178346799375ull
//   5231187342479144464ull -> 17301208792735827426ull
//   12956579884983977310ull -> 14046178675709204112ull
//   16877300195273226901ull -> 4765550430594314301ull
//   3518124402729136401ull -> 7483030404471798105ull
//   18194591487925347118ull -> 7997128395546901670ull
//   11275175479190670649ull -> 840332958357165777ull
//   1727531436455231448ull -> 740478509675061952ull
//   2812906101421470624ull -> 722644947950996648ull
//   14507886661839533642ull -> 14954960252344997250ull
//   13272932003274552705ull -> 9105803746374110633ull
//   1254610278521633748ull -> 7502034589005664338ull
//   5296589554740508017ull -> 4912899242642006383ull
//   5020844913341177189ull -> 6536977231217234571ull
//   6534636244690225506ull -> 9818191934865809756ull
//   18437577580270433421ull -> 1947166204241191135ull
//   13673021230426178520ull -> 9948292666280213466ull
//   10160723947616790626ull -> 12129204467206152165ull
//   600322673604262576ull -> 18397505290517640095ull
//   11221611113249085965ull -> 3484496395255014318ull
//   2328355405364402798ull -> 10158940191120117573ull
//   11300656303009114157ull -> 3599900080891250006ull
//   16771700425934511859ull -> 2523352643665786976ull
//   11126451407672334260ull -> 6090758879656369927ull
//   14182501097978637485ull -> 4535377656382922198ull
//   4654667524987087133ull -> 7330426164098921620ull
//   13979336787298677508ull -> 2739228614497042995ull
//   5593389497923022859ull -> 2584605907442310936ull
//   2748819722934504052ull -> 4968335839723864259ull
//   3185167942597426079ull -> 11230894092276043958ull
//   6037389201975695465ull -> 15687066908260860816ull
//   4480275903615486608ull -> 16366316158039625809ull
// expectation corrected (v19-E, kBracketsMag_rows, 40 of 40 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   2066977806072931245ull -> 357160593917001728ull
//   16983144648714401210ull -> 1367088814885629166ull
//   15154732921304022786ull -> 287323235851632294ull
//   7430506637177048339ull -> 16045756699822731600ull
//   6139822229162389754ull -> 13135689560889444372ull
//   16078416733277273651ull -> 11854950712426707972ull
//   12841894959897223357ull -> 7925187025432663817ull
//   14191204585146456892ull -> 6633703321685341395ull
//   3622843178346799375ull -> 4104072211950622040ull
//   17301208792735827426ull -> 7434875672168557443ull
//   14046178675709204112ull -> 5786698095493413500ull
//   4765550430594314301ull -> 16482929592882674954ull
//   7483030404471798105ull -> 5269590940989060304ull
//   7997128395546901670ull -> 8058999920878049372ull
//   840332958357165777ull -> 14585381469692231775ull
//   740478509675061952ull -> 1138810438475977261ull
//   722644947950996648ull -> 260823923338859754ull
//   14954960252344997250ull -> 688478973399870179ull
//   9105803746374110633ull -> 650200918600910455ull
//   7502034589005664338ull -> 12588212143642844613ull
//   4912899242642006383ull -> 4094759726207491032ull
//   6536977231217234571ull -> 13503618892702370984ull
//   9818191934865809756ull -> 17750941632463851516ull
//   1947166204241191135ull -> 15151194576654354422ull
//   9948292666280213466ull -> 6825948494367863103ull
//   12129204467206152165ull -> 17303881736078502733ull
//   18397505290517640095ull -> 18179306564848873449ull
//   3484496395255014318ull -> 771952960889069628ull
//   10158940191120117573ull -> 16658405033057303029ull
//   3599900080891250006ull -> 14621560559856470332ull
//   2523352643665786976ull -> 5398287334306475188ull
//   6090758879656369927ull -> 4872986020265265668ull
//   4535377656382922198ull -> 9997838899172977900ull
//   7330426164098921620ull -> 6944843506869705438ull
//   2739228614497042995ull -> 3332727370045095070ull
//   2584605907442310936ull -> 5092799111316890531ull
//   4968335839723864259ull -> 4451780574198029219ull
//   11230894092276043958ull -> 13669172117143703422ull
//   15687066908260860816ull -> 5803040722061771621ull
//   16366316158039625809ull -> 10498718013143678943ull
// expectation corrected (v19-D, kBracketsMag_rows, 28 of 40 values), because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); the receipt bars, folded counts and trades did not move; harvested with the TU's own switch on this tree (r5/v19-d):
//   6633703321685341395ull -> 11361883085123599477ull
//   8058999920878049372ull -> 12091950803929664533ull
//   14585381469692231775ull -> 13563671046532211882ull
//   1138810438475977261ull -> 12001241435211789402ull
//   260823923338859754ull -> 16774375451174745758ull
//   688478973399870179ull -> 4224856795496726447ull
//   650200918600910455ull -> 16977193853773916951ull
//   12588212143642844613ull -> 12075224046164885783ull
//   4094759726207491032ull -> 13164217118227363754ull
//   13503618892702370984ull -> 12622146661531112630ull
//   17750941632463851516ull -> 7736835571275902542ull
//   15151194576654354422ull -> 14635256632315754316ull
//   6825948494367863103ull -> 4064924431338044193ull
//   17303881736078502733ull -> 3581813565948608081ull
//   18179306564848873449ull -> 6489641499513072013ull
//   771952960889069628ull -> 8318149665198121584ull
//   16658405033057303029ull -> 4314907606986288281ull
//   14621560559856470332ull -> 124222954004018752ull
//   5398287334306475188ull -> 12885886306814112472ull
//   4872986020265265668ull -> 10568636995920463418ull
//   9997838899172977900ull -> 13435524033915440050ull
//   6944843506869705438ull -> 15055255835012471428ull
//   3332727370045095070ull -> 10282307508665938714ull
//   5092799111316890531ull -> 2500841977660255815ull
//   4451780574198029219ull -> 3687457776980188995ull
//   13669172117143703422ull -> 17217996485244538122ull
//   5803040722061771621ull -> 16847584222090599594ull
//   10498718013143678943ull -> 17233175003301036440ull
// expectation corrected (V19-FIX, kBracketsMag_rows, 40 of 40 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   357160593917001728ull -> 16815971932027180960ull
//   1367088814885629166ull -> 8203166635201027950ull
//   287323235851632294ull -> 17138741981140426534ull
//   16045756699822731600ull -> 1925655849137931056ull
//   13135689560889444372ull -> 14052428529967425108ull
//   11854950712426707972ull -> 9832333236513193860ull
//   7925187025432663817ull -> 16191684320998506441ull
//   11361883085123599477ull -> 8371860663058915477ull
//   4104072211950622040ull -> 8552593071486288536ull
//   7434875672168557443ull -> 1454522877014641667ull
//   5786698095493413500ull -> 2707471427108666620ull
//   16482929592882674954ull -> 16372300294283464170ull
//   5269590940989060304ull -> 13159511447411425168ull
//   12091950803929664533ull -> 7564232112284716309ull
//   13563671046532211882ull -> 1543613811599180298ull
//   12001241435211789402ull -> 15537720168749660922ull
//   16774375451174745758ull -> 1622379678095332862ull
//   4224856795496726447ull -> 12005994129115025487ull
//   16977193853773916951ull -> 5070356265405608919ull
//   12075224046164885783ull -> 13665825986379254999ull
//   13164217118227363754ull -> 5146373771364769642ull
//   12622146661531112630ull -> 6239145605357339126ull
//   7736835571275902542ull -> 3824110391792374830ull
//   14635256632315754316ull -> 6558902854431182828ull
//   4064924431338044193ull -> 8689860431737549825ull
//   3581813565948608081ull -> 7395806610126361265ull
//   6489641499513072013ull -> 4003508704365535789ull
//   8318149665198121584ull -> 15338849660478731120ull
//   4314907606986288281ull -> 12122897657346658873ull
//   124222954004018752ull -> 14082864916763771424ull
//   12885886306814112472ull -> 4695176159045771576ull
//   10568636995920463418ull -> 11640860124898684186ull
//   13435524033915440050ull -> 7934415857533705714ull
//   15055255835012471428ull -> 2180712887517991172ull
//   10282307508665938714ull -> 13696242844024611290ull
//   2500841977660255815ull -> 4388532892304967463ull
//   3687457776980188995ull -> 886913764131836035ull
//   17217996485244538122ull -> 6026087689782884746ull
//   16847584222090599594ull -> 7992738227861920074ull
//   17233175003301036440ull -> 2507370523932097816ull
// expectation corrected (INT26 v19 hash re-pin, kBracketsMag_rows, 40 of 40 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   16815971932027180960ull -> 7509436481287183131ull [H-THIN]
//   8203166635201027950ull -> 9787443206195299241ull [H-THIN]
//   17138741981140426534ull -> 9468051353845057081ull [H-THIN]
//   1925655849137931056ull -> 11617996857175938359ull [H-THIN]
//   14052428529967425108ull -> 17297388508275178983ull [H-THIN]
//   9832333236513193860ull -> 8305808312144255951ull [H-THIN]
//   16191684320998506441ull -> 6113367866531691422ull [H-THIN]
//   8371860663058915477ull -> 9106991683344179872ull [H-THIN]
//   8552593071486288536ull -> 14803910782973314363ull [H-THIN]
//   1454522877014641667ull -> 8372038073428945080ull [H-THIN]
//   2707471427108666620ull -> 7616171107040094915ull [H-THIN]
//   16372300294283464170ull -> 10072793551676710573ull [H-THIN]
//   13159511447411425168ull -> 202129580709274867ull [H-THIN]
//   7564232112284716309ull -> 4132398015409106530ull [H-THIN]
//   1543613811599180298ull -> 4510478381903057991ull [H-THIN]
//   15537720168749660922ull -> 8742602620032897417ull [H-THIN]
//   1622379678095332862ull -> 9123990550757961143ull [H-THIN]
//   12005994129115025487ull -> 11712877018079407950ull [H-THIN]
//   5070356265405608919ull -> 2366334284611481108ull [H-THIN]
//   13665825986379254999ull -> 13240125918553875754ull [H-THIN]
//   5146373771364769642ull -> 9789183794260015895ull [H-THIN]
//   6239145605357339126ull -> 14154778537780493947ull [H-THIN]
//   3824110391792374830ull -> 17674589416348533163ull [H-THIN]
//   6558902854431182828ull -> 12580566125972638241ull [H-THIN]
//   8689860431737549825ull -> 12408515542794035006ull [H-THIN]
//   7395806610126361265ull -> 12236372317329550998ull [H-THIN]
//   4003508704365535789ull -> 18175585318787098632ull [H-THIN]
//   15338849660478731120ull -> 10989358971982145541ull [H-THIN]
//   12122897657346658873ull -> 12151142627304375048ull [H-THIN]
//   14082864916763771424ull -> 7079152462663640793ull [H-THIN]
//   4695176159045771576ull -> 9430854713541920393ull [H-THIN]
//   11640860124898684186ull -> 10120897727742141847ull [H-THIN]
//   7934415857533705714ull -> 6015137363156052521ull [H-THIN]
//   2180712887517991172ull -> 9143335679527440329ull [H-THIN]
//   13696242844024611290ull -> 1965209665081157387ull [H-THIN]
//   4388532892304967463ull -> 16559717930979642786ull [H-THIN]
//   886913764131836035ull -> 6332179897502099272ull [H-THIN]
//   6026087689782884746ull -> 1448475308516474107ull [H-THIN]
//   7992738227861920074ull -> 7560963980189861213ull [H-THIN]
//   2507370523932097816ull -> 16163234093112718807ull [H-THIN]
// expectation corrected (WIN-CX exit-scratch re-pin, kBracketsMag_rows, 40 of 40 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   7509436481287183131ull -> 14772370572602165289ull
//   9787443206195299241ull -> 3541245475115789004ull
//   9468051353845057081ull -> 16164626207297303095ull
//   11617996857175938359ull -> 994774009524483835ull
//   17297388508275178983ull -> 2342545816666405525ull
//   8305808312144255951ull -> 17763694969861957933ull
//   6113367866531691422ull -> 6922548192948037219ull
//   9106991683344179872ull -> 4277068441556955800ull
//   14803910782973314363ull -> 481091205016890479ull
//   8372038073428945080ull -> 10056983989279636240ull
//   7616171107040094915ull -> 8240359965459306867ull
//   10072793551676710573ull -> 10603740383911384063ull
//   202129580709274867ull -> 7076082139713557253ull
//   4132398015409106530ull -> 16837722035081656968ull
//   4510478381903057991ull -> 14586222566217659033ull
//   8742602620032897417ull -> 16953607549137268991ull
//   9123990550757961143ull -> 7853956394603096249ull
//   11712877018079407950ull -> 4046703656103429912ull
//   2366334284611481108ull -> 4215026966619280838ull
//   13240125918553875754ull -> 3000732400522778469ull
//   9789183794260015895ull -> 8445379120839870765ull
//   14154778537780493947ull -> 16873279251934333301ull
//   17674589416348533163ull -> 18072356782225884823ull
//   12580566125972638241ull -> 2763151986763784525ull
//   12408515542794035006ull -> 7686182080215809901ull
//   12236372317329550998ull -> 8896093430633320074ull
//   18175585318787098632ull -> 17270349279279110809ull
//   10989358971982145541ull -> 12272290405617750234ull
//   12151142627304375048ull -> 16730125924283919013ull
//   7079152462663640793ull -> 716095897334180564ull
//   9430854713541920393ull -> 3321156326236756453ull
//   10120897727742141847ull -> 17658094018473688915ull
//   6015137363156052521ull -> 8673665532434083941ull
//   9143335679527440329ull -> 4095091789432133333ull
//   1965209665081157387ull -> 13802904149079047711ull
//   16559717930979642786ull -> 1623229609718994798ull
//   6332179897502099272ull -> 5266193512283167480ull
//   1448475308516474107ull -> 10923260430237410883ull
//   7560963980189861213ull -> 7244497726423240769ull
//   16163234093112718807ull -> 8382705040030568263ull
// expectation corrected (#1265 own-price limit, kBracketsMag_rows, 39 of 40 values), because #1265 fills an inside-bar order's limit and an exit limit at their own price, which moves the broker-state hash on every row after the first (three exits below fill at their own level); the at_bar and folded values did not move; harvested with this TU's P4 print on fb0e7ccb with #1265 (a print-only patch, not in this tree):
//   8235018306502366374ull -> 1739300626980608398ull
//   13519528304046828277ull -> 2130063139376177517ull
//   1961601911066246557ull -> 16617027408120421765ull
//   204206004456663299ull -> 8656454524866998587ull
//   529943736552714255ull -> 6132256520242872135ull
//   13122284837517848473ull -> 6896076177816789586ull
//   12457266540233409374ull -> 2056700816214480822ull
//   459191788052278209ull -> 641402967294629050ull
//   545047094964565454ull -> 17423188274976563625ull
//   2850473733660879085ull -> 10401970693399708961ull
//   7963326359194203588ull -> 15312150232440032155ull
//   4984680686223756522ull -> 14597527624834035322ull
//   9516314412948647627ull -> 8392245683556409435ull
//   1280073627648229306ull -> 12978511021557685366ull
//   8675627851910776576ull -> 8524634875340143540ull
//   18104270951748608742ull -> 12884666373921857894ull
//   18225799458503520295ull -> 8055863220416385847ull
//   18077853851432325577ull -> 4852978117586780913ull
//   11969622612767538814ull -> 10637597901077921424ull
//   14003000291714376038ull -> 6290874652138877614ull
//   14363395955584986390ull -> 4466492929384882886ull
//   7729060534644823324ull -> 4993807066132110936ull
//   1145621650402668090ull -> 5003001801589646126ull
//   9968038421633251926ull -> 9339841743312083407ull
//   14621327511183899201ull -> 6570529755407312927ull
//   7093660306049288358ull -> 15688180137933432464ull
//   10085617276538972765ull -> 1123401055517806771ull
//   15778742991657847182ull -> 14570416455320389632ull
//   15399135374223892351ull -> 15141162890488438977ull
//   9552047789453554070ull -> 15408455242080099920ull
//   15570654460225871524ull -> 8605815216502013660ull
//   4251044836775526834ull -> 15705131788023564114ull
//   2863566021580252098ull -> 7772493333279558664ull
//   5599114440250909396ull -> 5715303168665316480ull
//   12290890839642004921ull -> 14484237301096832329ull
//   9705485134884864067ull -> 11522886113032494890ull
//   9495049710068054432ull -> 12261962226570275795ull
//   17945033447697867554ull -> 2052813876395578335ull
//   11392015618649089644ull -> 7112417061464578743ull
constexpr std::uint64_t kBracketsMag_rows[] = {
    5366221613880942276ull, 14770158818773638777ull, 2982756299879801147ull, 6091416576370154091ull,
    12587669422892452737ull, 1125556991619237957ull, 479829187047109373ull, 2007566635612788213ull,
    5850215305435129115ull, 13285627042735614900ull, 9775089008821645192ull, 10046758752703659162ull,
    6509403987989422489ull, 9773397301857153006ull, 8953249488772042427ull, 11868723921014500127ull,
    1155552389426848056ull, 4139809296494848381ull, 2426268708567170478ull, 5533630525368860899ull,
    12213351593252602584ull, 276618034705172348ull, 5862651017871226522ull, 14541737851426447964ull,
    16514276440658295044ull, 15509180823523351176ull, 14789277671366321102ull, 968601139129781209ull,
    3328911879392885450ull, 18243669366856083447ull, 8372438369992109415ull, 9551354643613442585ull,
    1810945722924838575ull, 8649110107236841591ull, 11179332615004788874ull, 14198890196728424703ull,
    3553395298998613197ull, 17383074094859304976ull, 9471945200075340438ull, 12132980368298196934ull,
};
constexpr std::uint64_t kBracketsMag_at_bar[] = {
    4ull, 0ull, 25ull, 0ull,
    29ull, 0ull, 34ull, 0ull,
    39ull, 0ull, 44ull, 0ull,
    49ull, 0ull, 63ull, 0ull,
    68ull, 0ull, 73ull, 0ull,
    78ull, 0ull, 90ull, 0ull,
    94ull, 0ull, 102ull, 0ull,
    107ull, 0ull, 112ull, 0ull,
    120ull, 0ull, 125ull, 0ull,
    130ull, 0ull, 151ull, 0ull,
    155ull, 0ull, 160ull, 0ull,
    165ull, 0ull, 170ull, 0ull,
    175ull, 0ull, 196ull, 0ull,
    200ull, 0ull, 205ull, 0ull,
    210ull, 0ull, 215ull, 0ull,
    220ull, 0ull, 228ull, 0ull,
    233ull, 0ull, 238ull, 0ull,
    246ull, 0ull, 251ull, 0ull,
    256ull, 0ull, 270ull, 0ull,
    275ull, 0ull, 288ull, 0ull,
};
constexpr std::uint64_t kBracketsMag_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    25ull, 0ull, 25ull, 0ull,
    29ull, 0ull, 29ull, 0ull,
    34ull, 0ull, 34ull, 0ull,
    39ull, 0ull, 39ull, 0ull,
    44ull, 0ull, 44ull, 0ull,
    49ull, 0ull, 49ull, 0ull,
    63ull, 0ull, 63ull, 0ull,
    68ull, 0ull, 68ull, 0ull,
    73ull, 0ull, 73ull, 0ull,
    78ull, 0ull, 78ull, 0ull,
    90ull, 0ull, 90ull, 0ull,
    94ull, 0ull, 94ull, 0ull,
    102ull, 0ull, 102ull, 0ull,
    107ull, 0ull, 107ull, 0ull,
    112ull, 0ull, 112ull, 0ull,
    120ull, 0ull, 120ull, 0ull,
    125ull, 0ull, 125ull, 0ull,
    130ull, 0ull, 130ull, 0ull,
    151ull, 0ull, 151ull, 0ull,
    155ull, 0ull, 155ull, 0ull,
    160ull, 0ull, 160ull, 0ull,
    165ull, 0ull, 165ull, 0ull,
    170ull, 0ull, 170ull, 0ull,
    175ull, 0ull, 175ull, 0ull,
    196ull, 0ull, 196ull, 0ull,
    200ull, 0ull, 200ull, 0ull,
    205ull, 0ull, 205ull, 0ull,
    210ull, 0ull, 210ull, 0ull,
    215ull, 0ull, 215ull, 0ull,
    220ull, 0ull, 220ull, 0ull,
    228ull, 0ull, 228ull, 0ull,
    233ull, 0ull, 233ull, 0ull,
    238ull, 0ull, 238ull, 0ull,
    246ull, 0ull, 246ull, 0ull,
    251ull, 0ull, 251ull, 0ull,
    256ull, 0ull, 256ull, 0ull,
    270ull, 0ull, 270ull, 0ull,
    275ull, 0ull, 275ull, 0ull,
    288ull, 0ull, 288ull, 0ull,
    288ull, 0ull,
};
// expectation corrected: kBracketsMag_final 4480275903615486608ull -> 16366316158039625809ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kBracketsMag_final 16366316158039625809ull -> 10498718013143678943ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (v19-D): kBracketsMag_final 10498718013143678943ull -> 17233175003301036440ull, because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); the receipt bars, folded counts and trades did not move; harvested with the TU's own switch on this tree (r5/v19-d).
// expectation corrected (V19-FIX): kBracketsMag_final 17233175003301036440ull -> 2507370523932097816ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kBracketsMag_final 2507370523932097816ull -> 16163234093112718807ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kBracketsMag_final 16163234093112718807ull -> 8382705040030568263ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
// expectation corrected (#1265 own-price limit): kBracketsMag_final 11392015618649089644ull -> 7112417061464578743ull, and kBracketsMag_trades exit prices in rows 1, 3 and 4: 101.25 -> 101, 102.25 -> 102, 101.25 -> 101, because the synthesized path books these inside-bar exit limits at their own levels instead of the crossing samples. Times, entry prices, quantities and the other two trades did not move; harvested with the same P4 print on fb0e7ccb.
// No TradingView side: the three exit prices are pins on the invented Brackets feed, and the final hash is engine state.
constexpr std::uint64_t kBracketsMag_final = 12132980368298196934ull;
constexpr Trade kBracketsMag_trades[] = {
    {1736121660000LL, 1736121660000LL, 100.75, 101, 2, 0},
    {1736122020000LL, 1736122260000LL, 100.75, 102, 2, 0},
    {1736122740000LL, 1736122740000LL, 101.75, 102, 2, 0},
    {1736123100000LL, 1736123100000LL, 100.75, 101, 2, 0},
    {1736123820000LL, 1736123940000LL, 101.75, 100.5, 2, 0},
};

// expectation corrected (kGroups_rows, 40 of 40 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   7724584198093564595ull -> 16959315319659428706ull
//   14037535911552261334ull -> 9662782895242222699ull
//   14964184649618471106ull -> 17816916981472989463ull
//   15837640502650876441ull -> 16783326897651268624ull
//   5841811833025652711ull -> 8627445157846423902ull
//   6880597703884275978ull -> 13208584798542801635ull
//   4022005563316796046ull -> 2101662584429674147ull
//   11646411279043485842ull -> 8350221208381710507ull
//   2025125997917000074ull -> 11023914496373191959ull
//   14963035782174266194ull -> 8970719140330989017ull
//   13703469485999267191ull -> 8809128085283224552ull
//   11785310893319292714ull -> 15134200687472324629ull
//   5562700109292854673ull -> 12839064763128685398ull
//   13051181478567279819ull -> 2450199763159819404ull
//   15362637042632761092ull -> 14489847597850597811ull
//   11337152299125080166ull -> 12503781073680909675ull
//   14366095805963646679ull -> 15648754151211460078ull
//   13006999377430155062ull -> 16403540582549544943ull
//   18251237808884358198ull -> 17245322386798152001ull
//   3367226118791643879ull -> 17702050786000427762ull
//   10112133094528063767ull -> 4027212867442561517ull
//   5632786340700576450ull -> 2797898948342005516ull
//   9542058346449055539ull -> 5138107884381572717ull
//   5336767761041012898ull -> 16832838614521747926ull
//   5050327092814624473ull -> 1285807415224659549ull
//   9259344525213473815ull -> 6129991478908546495ull
//   14339458378944358911ull -> 5082936380358681415ull
//   11531371741958840313ull -> 4027714083808551061ull
//   6841871301419080046ull -> 287899484953659282ull
//   16333070905054532344ull -> 10206789455209287636ull
//   15431932348706501099ull -> 1589168646241316596ull
//   7926864697956809263ull -> 12931580635097389404ull
//   175881041745163829ull -> 13827449540800183354ull
//   1160678453166274165ull -> 17058419353919972154ull
//   624762104954538763ull -> 9767049155939025580ull
//   9950397847729605829ull -> 18150435143310974930ull
//   7375119601134904582ull -> 4966203015418151185ull
//   5972030537660888252ull -> 7461966957553468455ull
//   10485455422255788959ull -> 8230861333685497064ull
//   11093578271132015941ull -> 2748401044783380800ull
// expectation corrected (v19-E, kGroups_rows, 40 of 40 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   16959315319659428706ull -> 2251190330680026869ull
//   9662782895242222699ull -> 7887834686192888166ull
//   17816916981472989463ull -> 3855968558637463435ull
//   16783326897651268624ull -> 2546062310896875234ull
//   8627445157846423902ull -> 600437454323137621ull
//   13208584798542801635ull -> 16674487917741010732ull
//   2101662584429674147ull -> 4610683579624476637ull
//   8350221208381710507ull -> 15092384830490081514ull
//   11023914496373191959ull -> 14071508027291531173ull
//   8970719140330989017ull -> 6111309149023879865ull
//   8809128085283224552ull -> 18103735437698418633ull
//   15134200687472324629ull -> 3959243710668744815ull
//   12839064763128685398ull -> 3952210482411450856ull
//   2450199763159819404ull -> 3490143314173465755ull
//   14489847597850597811ull -> 14538602064706366786ull
//   12503781073680909675ull -> 5218037555664020499ull
//   15648754151211460078ull -> 225708733966286232ull
//   16403540582549544943ull -> 9782719631545392594ull
//   17245322386798152001ull -> 14940244590911598032ull
//   17702050786000427762ull -> 12346330238722784478ull
//   4027212867442561517ull -> 13467268729476158219ull
//   2797898948342005516ull -> 16944155163988596044ull
//   5138107884381572717ull -> 3768322604539017323ull
//   16832838614521747926ull -> 17328156936260981351ull
//   1285807415224659549ull -> 4766285883157907692ull
//   6129991478908546495ull -> 11123152710249472138ull
//   5082936380358681415ull -> 1712228033902812862ull
//   4027714083808551061ull -> 8137321895545044533ull
//   287899484953659282ull -> 4135452977285764992ull
//   10206789455209287636ull -> 1035023176731878356ull
//   1589168646241316596ull -> 10069202913180375095ull
//   12931580635097389404ull -> 12120236779844291703ull
//   13827449540800183354ull -> 3940468084958498734ull
//   17058419353919972154ull -> 16394284185178237666ull
//   9767049155939025580ull -> 1347962035407032299ull
//   18150435143310974930ull -> 11984308608154771468ull
//   4966203015418151185ull -> 14161529370115150918ull
//   7461966957553468455ull -> 7242134762483671893ull
//   8230861333685497064ull -> 1865370244366172271ull
//   2748401044783380800ull -> 10203291295434148760ull
// expectation corrected (V19-FIX, kGroups_rows, 40 of 40 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   2251190330680026869ull -> 428451890117060597ull
//   7887834686192888166ull -> 16045090594768170214ull
//   3855968558637463435ull -> 18166866907386903819ull
//   2546062310896875234ull -> 6958941312543333314ull
//   600437454323137621ull -> 12357763379855329333ull
//   16674487917741010732ull -> 10319108494843725228ull
//   4610683579624476637ull -> 8057235825342986589ull
//   15092384830490081514ull -> 775027953877311050ull
//   14071508027291531173ull -> 14610483346660466821ull
//   6111309149023879865ull -> 1198104509264338521ull
//   18103735437698418633ull -> 15842771393076564009ull
//   3959243710668744815ull -> 5342656873780671151ull
//   3952210482411450856ull -> 2165268433984104ull
//   3490143314173465755ull -> 16270682949794220379ull
//   14538602064706366786ull -> 14994318600896901474ull
//   5218037555664020499ull -> 3023615581009694835ull
//   225708733966286232ull -> 13496533941019930808ull
//   9782719631545392594ull -> 6174715221277441970ull
//   14940244590911598032ull -> 5113739070112146000ull
//   12346330238722784478ull -> 1772495940269705534ull
//   13467268729476158219ull -> 10686035606077590379ull
//   16944155163988596044ull -> 17379645375024748460ull
//   3768322604539017323ull -> 3810215059026298411ull
//   17328156936260981351ull -> 6980015280280300871ull
//   4766285883157907692ull -> 17653590613423189804ull
//   11123152710249472138ull -> 5097055414090822762ull
//   1712228033902812862ull -> 16040617079938685278ull
//   8137321895545044533ull -> 7474835689400851509ull
//   4135452977285764992ull -> 3588654748202396640ull
//   1035023176731878356ull -> 482256096822295700ull
//   10069202913180375095ull -> 491618572355040023ull
//   12120236779844291703ull -> 15447520409861182807ull
//   3940468084958498734ull -> 13546661642780035054ull
//   16394284185178237666ull -> 586417508450537570ull
//   1347962035407032299ull -> 16805284807511709227ull
//   11984308608154771468ull -> 14582173341406959084ull
//   14161529370115150918ull -> 4670485499468050406ull
//   7242134762483671893ull -> 8464039108905730677ull
//   1865370244366172271ull -> 16757005045255032303ull
//   10203291295434148760ull -> 14459029476982242904ull
// expectation corrected (INT26 v19 hash re-pin, kGroups_rows, 40 of 40 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   428451890117060597ull -> 16343339797501156050ull [H-THIN]
//   16045090594768170214ull -> 4412441122235541001ull [H-THIN]
//   18166866907386903819ull -> 8796315700613324416ull [H-THIN]
//   6958941312543333314ull -> 7395320384889894535ull [H-THIN]
//   12357763379855329333ull -> 14779897915981054858ull [H-THIN]
//   10319108494843725228ull -> 12902321761157770999ull [H-THIN]
//   8057235825342986589ull -> 13233007585699491660ull [H-THIN]
//   775027953877311050ull -> 4759091960862828143ull [H-THIN]
//   14610483346660466821ull -> 9823824249826547972ull [H-THIN]
//   1198104509264338521ull -> 10222432195471458288ull [H-THIN]
//   15842771393076564009ull -> 12268080935222816256ull [H-THIN]
//   5342656873780671151ull -> 1820590039511046510ull [H-THIN]
//   2165268433984104ull -> 13378031530146436277ull [H-THIN]
//   16270682949794220379ull -> 12953190010614641206ull [H-THIN]
//   14994318600896901474ull -> 1053166407871468103ull [H-THIN]
//   3023615581009694835ull -> 9272374160641534696ull [H-THIN]
//   13496533941019930808ull -> 10364329263136600283ull [H-THIN]
//   6174715221277441970ull -> 4225956051004008949ull [H-THIN]
//   5113739070112146000ull -> 7108588782921604133ull [H-THIN]
//   1772495940269705534ull -> 5489213286228074399ull [H-THIN]
//   10686035606077590379ull -> 10616002336161510798ull [H-THIN]
//   17379645375024748460ull -> 9622546459129830553ull [H-THIN]
//   3810215059026298411ull -> 944039958041978562ull [H-THIN]
//   6980015280280300871ull -> 15116276931277952764ull [H-THIN]
//   17653590613423189804ull -> 10604949906509802561ull [H-THIN]
//   5097055414090822762ull -> 2073356378818895203ull [H-THIN]
//   16040617079938685278ull -> 2582840377395668879ull [H-THIN]
//   7474835689400851509ull -> 2562757827364035110ull [H-THIN]
//   3588654748202396640ull -> 12699965404948142476ull [H-THIN]
//   482256096822295700ull -> 1195332705294901458ull [H-THIN]
//   491618572355040023ull -> 16972648823711764497ull [H-THIN]
//   15447520409861182807ull -> 4481092489104066192ull [H-THIN]
//   13546661642780035054ull -> 7005130885374206459ull [H-THIN]
//   586417508450537570ull -> 6610411880574253007ull [H-THIN]
//   16805284807511709227ull -> 3204572366595249610ull [H-THIN]
//   14582173341406959084ull -> 2120665229545761995ull [H-THIN]
//   4670485499468050406ull -> 6282585683572106081ull [H-THIN]
//   8464039108905730677ull -> 12064630322548111510ull [H-THIN]
//   16757005045255032303ull -> 1478230385172911488ull [H-THIN]
//   14459029476982242904ull -> 11603812731166869657ull [H-THIN]
// expectation corrected (global exit children, kGroups_rows, 33 of 40 values), because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4); the trades did not move; harvested with PINEFORGE_P4_HARVEST against main 700c5d24 (every old pin reproduced) and this tree:
//   4759091960862828143ull -> 15986803836345379555ull
//   9823824249826547972ull -> 194849727189763168ull
//   3367974332034477750ull -> 11499983239545244962ull
//   2753028355014566561ull -> 2415423625359598685ull
//   10234103761436216838ull -> 2014053493974939754ull
//   11596526912649217871ull -> 1023101308187140347ull
//   11244016696670400502ull -> 17337345880330376898ull
//   5498200097845717949ull -> 18072117585214201705ull
//   1285712316434115110ull -> 16008342382767913597ull
//   7752081048512699947ull -> 4713675362681950076ull
//   14957227298605160858ull -> 699957985091383797ull
//   2797786839839741211ull -> 10303941292708404100ull
//   17524508282913119032ull -> 17062367653942002759ull
//   258830461705510047ull -> 3518084317989491968ull
//   5258299412396125479ull -> 6174152327906766296ull
//   11391672083081477777ull -> 5567168590021465106ull
//   11337637995714223416ull -> 5456609891224570673ull
//   4145221672849159830ull -> 11904861669463511055ull
//   18129308899206687414ull -> 13757396988289745907ull
//   157724745191766488ull -> 17320733070045564125ull
//   2858839548381076336ull -> 13139014375445360729ull
//   3558242964956867075ull -> 5346861656492607729ull
//   4785185599700229079ull -> 27917356546521749ull
//   1725255261693593403ull -> 9555950502333804693ull
//   5113959160023798689ull -> 7017784402727529427ull
//   2130444047323073853ull -> 16637164076161391ull
//   1066578971090051403ull -> 18070468290618701589ull
//   2037921988155471324ull -> 1356655075529356522ull
//   2100850305843993844ull -> 4579629440840878774ull
//   5021911541248681164ull -> 8164448039273338242ull
//   3312743446207326357ull -> 11605182429875977335ull
//   3959249222693067018ull -> 5978625746294839748ull
//   6790059673110986705ull -> 5687380306928373147ull
// expectation corrected (WIN-CX exit-scratch re-pin, kGroups_rows, 40 of 40 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   16343339797501156050ull -> 8149574256620571400ull
//   4412441122235541001ull -> 9452220048960123699ull
//   8796315700613324416ull -> 5014864763311543710ull
//   7395320384889894535ull -> 9845887649078834321ull
//   14779897915981054858ull -> 9633882500730804985ull
//   12902321761157770999ull -> 14790053904316442280ull
//   13233007585699491660ull -> 12970279065899688541ull
//   15986803836345379555ull -> 758824995401920733ull
//   194849727189763168ull -> 13423694799001218438ull
//   11499983239545244962ull -> 9997209956909765168ull
//   2415423625359598685ull -> 2377926941251532767ull
//   2014053493974939754ull -> 7449185459799626080ull
//   1023101308187140347ull -> 908228086240616613ull
//   17337345880330376898ull -> 11925035454154544608ull
//   18072117585214201705ull -> 8742732196372271767ull
//   16008342382767913597ull -> 2721876755089227065ull
//   4713675362681950076ull -> 11081296971126461000ull
//   699957985091383797ull -> 1790783303056802317ull
//   10303941292708404100ull -> 8701845699121092617ull
//   17062367653942002759ull -> 2150570120291922006ull
//   3518084317989491968ull -> 10309334609068339499ull
//   6174152327906766296ull -> 8144417155638163607ull
//   5567168590021465106ull -> 8998000475041273799ull
//   5456609891224570673ull -> 2005829497077687089ull
//   11904861669463511055ull -> 17433447303686189787ull
//   13757396988289745907ull -> 6824267978301301247ull
//   17320733070045564125ull -> 7688765918930465405ull
//   13139014375445360729ull -> 803590210213966513ull
//   5346861656492607729ull -> 11502677004251635735ull
//   27917356546521749ull -> 16880876036716024167ull
//   9555950502333804693ull -> 16870610111116598887ull
//   7017784402727529427ull -> 408764630371793620ull
//   16637164076161391ull -> 14104523167441794022ull
//   18070468290618701589ull -> 13475398159129115460ull
//   1356655075529356522ull -> 15492569784598099287ull
//   4579629440840878774ull -> 4950126741795960551ull
//   8164448039273338242ull -> 10344240864223455323ull
//   11605182429875977335ull -> 13401526180459849746ull
//   5978625746294839748ull -> 14130476965657888457ull
//   5687380306928373147ull -> 4817697834117593881ull
constexpr std::uint64_t kGroups_rows[] = {
    18404131384236995516ull, 3080847995010395563ull, 11114806886575837814ull, 13312410064672182861ull,
    13828173762715820069ull, 253364759639738397ull, 444106062377334319ull, 15842942478988196002ull,
    13903499805337048817ull, 7454843819013707887ull, 15143774102853148816ull, 14683895571600581843ull,
    6965052429700323990ull, 15527869696957748047ull, 13180069943648132179ull, 16144817726620925821ull,
    2656715152437018415ull, 15381732906232919478ull, 7779737646131279192ull, 11821403959655805336ull,
    15157139859746466800ull, 3788300065339771032ull, 2486430220897775679ull, 610534483345316251ull,
    15376194053325838684ull, 15158423081922619688ull, 14745066274184140122ull, 11531879149693281538ull,
    8740844403810054040ull, 3300950592711885364ull, 4211599871884292437ull, 3737062529392689630ull,
    14478558979620433077ull, 12646090264475979983ull, 2556705152696551988ull, 2249741117457114844ull,
    18421448670267441616ull, 16989023333451444881ull, 12482592792982578542ull, 8243036929427660294ull,
};
constexpr std::uint64_t kGroups_at_bar[] = {
    4ull, 0ull, 9ull, 0ull,
    16ull, 0ull, 21ull, 0ull,
    31ull, 28ull, 36ull, 28ull,
    42ull, 40ull, 53ull, 51ull,
    58ull, 51ull, 63ull, 51ull,
    70ull, 51ull, 75ull, 51ull,
    82ull, 51ull, 87ull, 51ull,
    92ull, 51ull, 107ull, 105ull,
    112ull, 105ull, 117ull, 105ull,
    127ull, 124ull, 132ull, 124ull,
    142ull, 139ull, 147ull, 139ull,
    152ull, 139ull, 161ull, 157ull,
    166ull, 157ull, 171ull, 157ull,
    178ull, 157ull, 183ull, 157ull,
    194ull, 193ull, 199ull, 193ull,
    207ull, 204ull, 218ull, 216ull,
    223ull, 216ull, 228ull, 216ull,
    235ull, 216ull, 240ull, 216ull,
    247ull, 216ull, 252ull, 216ull,
    257ull, 216ull, 265ull, 262ull,
};
constexpr std::uint64_t kGroups_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    9ull, 0ull, 9ull, 0ull,
    16ull, 0ull, 16ull, 0ull,
    21ull, 0ull, 21ull, 0ull,
    31ull, 28ull, 31ull, 28ull,
    36ull, 28ull, 36ull, 28ull,
    42ull, 40ull, 42ull, 40ull,
    53ull, 51ull, 53ull, 51ull,
    58ull, 51ull, 58ull, 51ull,
    63ull, 51ull, 63ull, 51ull,
    70ull, 51ull, 70ull, 51ull,
    75ull, 51ull, 75ull, 51ull,
    82ull, 51ull, 82ull, 51ull,
    87ull, 51ull, 87ull, 51ull,
    92ull, 51ull, 92ull, 51ull,
    107ull, 105ull, 107ull, 105ull,
    112ull, 105ull, 112ull, 105ull,
    117ull, 105ull, 117ull, 105ull,
    127ull, 124ull, 127ull, 124ull,
    132ull, 124ull, 132ull, 124ull,
    142ull, 139ull, 142ull, 139ull,
    147ull, 139ull, 147ull, 139ull,
    152ull, 139ull, 152ull, 139ull,
    161ull, 157ull, 161ull, 157ull,
    166ull, 157ull, 166ull, 157ull,
    171ull, 157ull, 171ull, 157ull,
    178ull, 157ull, 178ull, 157ull,
    183ull, 157ull, 183ull, 157ull,
    194ull, 193ull, 194ull, 193ull,
    199ull, 193ull, 199ull, 193ull,
    207ull, 204ull, 207ull, 204ull,
    218ull, 216ull, 218ull, 216ull,
    223ull, 216ull, 223ull, 216ull,
    228ull, 216ull, 228ull, 216ull,
    235ull, 216ull, 235ull, 216ull,
    240ull, 216ull, 240ull, 216ull,
    247ull, 216ull, 247ull, 216ull,
    252ull, 216ull, 252ull, 216ull,
    257ull, 216ull, 257ull, 216ull,
    265ull, 262ull, 265ull, 262ull,
    265ull, 262ull,
};
// expectation corrected: kGroups_final 11093578271132015941ull -> 2748401044783380800ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kGroups_final 2748401044783380800ull -> 10203291295434148760ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kGroups_final 10203291295434148760ull -> 14459029476982242904ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kGroups_final 14459029476982242904ull -> 11603812731166869657ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (global exit children): kGroups_final 6790059673110986705ull -> 5687380306928373147ull, because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4); the trades did not move; harvested with PINEFORGE_P4_HARVEST against main 700c5d24 (every old pin reproduced) and this tree
// expectation corrected (WIN-CX exit-scratch re-pin): kGroups_final 5687380306928373147ull -> 4817697834117593881ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kGroups_final = 8243036929427660294ull;
constexpr Trade kGroups_trades[] = {
    // Derived from rule 15 (machine play): A buys two at 100.75 on bar 6 and covers the short o1 opened at 102.25.
    {1736121840000LL, 1736121960000LL, 102.25, 100.75, 1, 0},
    // Derived from rule 16 (machine play): A opens one long with the remainder; close_all sells it at bar 7's open.
    {1736121960000LL, 1736122020000LL, 100.75, 100.75, 1, 0},
    {1736122500000LL, 1736122800000LL, 100.5, 102.5, 1, 0},
    {1736122500000LL, 1736122980000LL, 100.5, 101, 1, 0},
    {1736122680000LL, 1736122980000LL, 101, 101, 2, 0},
    {1736123280000LL, 1736123400000LL, 102.25, 100.75, 1, 0},
    {1736123280000LL, 1736123400000LL, 102.75, 100.75, 1, 0},
    {1736123280000LL, 1736123460000LL, 102.75, 100.75, 1, 0},
    {1736123940000LL, 1736123940000LL, 100.5, 100.75, 2, 1},
};

// expectation corrected (kGroupsMag_rows, 40 of 40 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   5733365443022361725ull -> 1611239520478642856ull
//   1770031795907811498ull -> 5866513899520841783ull
//   6470203284857417282ull -> 6508685523332948271ull
//   13680705116515132995ull -> 11711942189022294022ull
//   16280306007782621573ull -> 10251787494203051888ull
//   17886876073090196864ull -> 17222088111894449605ull
//   13570091299407770576ull -> 10002193254540806393ull
//   17049172465269546805ull -> 12128502854266259852ull
//   6168640773089004757ull -> 5215002702401697160ull
//   4304075059045850359ull -> 14664867756512403864ull
//   13725508340902668646ull -> 7778537362290504957ull
//   3951890106122286393ull -> 1929768523184405330ull
//   9085666311990288374ull -> 3074823437879012325ull
//   12954585096737187612ull -> 2742646780404396623ull
//   6795169276410185767ull -> 7180335848611606196ull
//   12139316376347823538ull -> 2571569628461962507ull
//   6087488785891629379ull -> 17195420035517546006ull
//   3648533416536772720ull -> 12525717851995742497ull
//   16869591150172377173ull -> 1063826586028025722ull
//   14514487283608884298ull -> 10808329718739825167ull
//   12777372886064072601ull -> 13912096044489095787ull
//   8639486342548277404ull -> 13042906520217320818ull
//   14296087827019584825ull -> 1442615894010468807ull
//   7513667181080739246ull -> 14799580633817596562ull
//   16005201315071742289ull -> 11935762791987006229ull
//   7683997310820400007ull -> 1721066826117845343ull
//   274527616443811739ull -> 5770688305792740627ull
//   13774001486483371441ull -> 2952829295520316285ull
//   2038523230773680902ull -> 6397349821788388202ull
//   4394512243199420690ull -> 12284527337305917294ull
//   6875720906349168873ull -> 14846602744029861853ull
//   3027886066460029894ull -> 10479854529203197188ull
//   12678959196294236002ull -> 5432128453790480032ull
//   11136522415607694552ull -> 12143796197516788982ull
//   2000687809818107336ull -> 6044096889576589326ull
//   4060242198356548732ull -> 9866588356308180182ull
//   14187333568294550129ull -> 1393789522186000127ull
//   12558284470601575633ull -> 7651563840620793587ull
//   13092014301223548584ull -> 10759678117498166630ull
//   8471333527175518852ull -> 17786987883651578348ull
// expectation corrected (v19-E, kGroupsMag_rows, 40 of 40 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   1611239520478642856ull -> 1771071767131182639ull
//   5866513899520841783ull -> 2319264234820563061ull
//   6508685523332948271ull -> 3968516947995724204ull
//   11711942189022294022ull -> 13748929559384796587ull
//   10251787494203051888ull -> 14337866189563969968ull
//   17222088111894449605ull -> 121300902977360074ull
//   10002193254540806393ull -> 13930328507840437447ull
//   12128502854266259852ull -> 11293074932416602936ull
//   5215002702401697160ull -> 17806644710829561148ull
//   14664867756512403864ull -> 11345590561057098901ull
//   7778537362290504957ull -> 16975877748262402349ull
//   1929768523184405330ull -> 10562941317592452443ull
//   3074823437879012325ull -> 12227261626285808416ull
//   2742646780404396623ull -> 3101225148965538227ull
//   7180335848611606196ull -> 3221854327620463942ull
//   2571569628461962507ull -> 17879106457247694620ull
//   17195420035517546006ull -> 12516768081916550737ull
//   12525717851995742497ull -> 1139783168782783090ull
//   1063826586028025722ull -> 12488380805259075729ull
//   10808329718739825167ull -> 17657402560985447898ull
//   13912096044489095787ull -> 329254244800689628ull
//   13042906520217320818ull -> 3662055418137315433ull
//   1442615894010468807ull -> 7047152031506478874ull
//   14799580633817596562ull -> 1983174958676155844ull
//   11935762791987006229ull -> 923225174573989794ull
//   1721066826117845343ull -> 18280876562855262839ull
//   5770688305792740627ull -> 13719457309818612247ull
//   2952829295520316285ull -> 1969493590092048305ull
//   6397349821788388202ull -> 4113075276561899954ull
//   12284527337305917294ull -> 13646979131324573792ull
//   14846602744029861853ull -> 15106529513333095294ull
//   10479854529203197188ull -> 17890990718808582694ull
//   5432128453790480032ull -> 6506735898811973185ull
//   12143796197516788982ull -> 9170129921256422232ull
//   6044096889576589326ull -> 7575139446008419839ull
//   9866588356308180182ull -> 11761619212592004855ull
//   1393789522186000127ull -> 7566433005087203435ull
//   7651563840620793587ull -> 6230002762718235250ull
//   10759678117498166630ull -> 14578437808706486766ull
//   17786987883651578348ull -> 12557658352255323163ull
// expectation corrected (V19-FIX, kGroupsMag_rows, 40 of 40 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   1771071767131182639ull -> 18395077400277767983ull
//   2319264234820563061ull -> 12064304672483746293ull
//   3968516947995724204ull -> 14523426078186844972ull
//   13748929559384796587ull -> 8862832225214863179ull
//   14337866189563969968ull -> 14588621505662414032ull
//   121300902977360074ull -> 4447156622707225162ull
//   13930328507840437447ull -> 4361493804042466119ull
//   11293074932416602936ull -> 1804450653994911768ull
//   17806644710829561148ull -> 14783451729418173724ull
//   11345590561057098901ull -> 8082972508033422197ull
//   16975877748262402349ull -> 8979544420957768909ull
//   10562941317592452443ull -> 7493375864971444891ull
//   12227261626285808416ull -> 2222992351194986144ull
//   3101225148965538227ull -> 11771896598749089907ull
//   3221854327620463942ull -> 12560649180545194470ull
//   17879106457247694620ull -> 14421558832844187772ull
//   12516768081916550737ull -> 4296761660805133425ull
//   1139783168782783090ull -> 742061714794648722ull
//   12488380805259075729ull -> 14109205439874640145ull
//   17657402560985447898ull -> 6057192239224243194ull
//   329254244800689628ull -> 18247263908222071868ull
//   3662055418137315433ull -> 17174776223039553865ull
//   7047152031506478874ull -> 13727420337195600730ull
//   1983174958676155844ull -> 2818312375125287588ull
//   923225174573989794ull -> 9915087812300743522ull
//   18280876562855262839ull -> 7161399393808283031ull
//   13719457309818612247ull -> 2862680592861432951ull
//   1969493590092048305ull -> 1307007383947855281ull
//   4113075276561899954ull -> 18356049985413183826ull
//   13646979131324573792ull -> 15935937615335005856ull
//   15106529513333095294ull -> 16415296467281494110ull
//   17890990718808582694ull -> 16803171265864625638ull
//   6506735898811973185ull -> 10957401283361829601ull
//   9170129921256422232ull -> 11252967136817419064ull
//   7575139446008419839ull -> 4760661672048575327ull
//   11761619212592004855ull -> 14915144339907298167ull
//   7566433005087203435ull -> 575503570718308907ull
//   6230002762718235250ull -> 5741952581690045810ull
//   14578437808706486766ull -> 1055864288829102030ull
//   12557658352255323163ull -> 16431710829567235323ull
// expectation corrected (INT26 v19 hash re-pin, kGroupsMag_rows, 40 of 40 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   18395077400277767983ull -> 2680312739779497464ull [H-THIN]
//   12064304672483746293ull -> 822058034361535600ull [H-THIN]
//   14523426078186844972ull -> 3962469670734696157ull [H-THIN]
//   8862832225214863179ull -> 17411473840245726690ull [H-THIN]
//   14588621505662414032ull -> 5739216726257722739ull [H-THIN]
//   4447156622707225162ull -> 4823834691276900811ull [H-THIN]
//   4361493804042466119ull -> 14557402943266793758ull [H-THIN]
//   1804450653994911768ull -> 17153420186503897123ull [H-THIN]
//   14783451729418173724ull -> 11456037253658883689ull [H-THIN]
//   8082972508033422197ull -> 2071497720185716146ull [H-THIN]
//   8979544420957768909ull -> 10228359593541992710ull [H-THIN]
//   7493375864971444891ull -> 8164374031973170202ull [H-THIN]
//   2222992351194986144ull -> 14741153401126253421ull [H-THIN]
//   11771896598749089907ull -> 5321723665543660526ull [H-THIN]
//   12560649180545194470ull -> 13847739486469904387ull [H-THIN]
//   14421558832844187772ull -> 5160912244748048563ull [H-THIN]
//   4296761660805133425ull -> 9669498150986227540ull [H-THIN]
//   742061714794648722ull -> 8947635553433824973ull [H-THIN]
//   14109205439874640145ull -> 12178890551572236268ull [H-THIN]
//   6057192239224243194ull -> 5673400076925890495ull [H-THIN]
//   18247263908222071868ull -> 15315129035357191511ull [H-THIN]
//   17174776223039553865ull -> 13281596230891049428ull [H-THIN]
//   13727420337195600730ull -> 4615956555268131813ull [H-THIN]
//   2818312375125287588ull -> 5864244316711809037ull [H-THIN]
//   9915087812300743522ull -> 1805681795225876151ull [H-THIN]
//   7161399393808283031ull -> 3885225909948070556ull [H-THIN]
//   2862680592861432951ull -> 16301392942591338516ull [H-THIN]
//   1307007383947855281ull -> 16771933549340211026ull [H-THIN]
//   18356049985413183826ull -> 1873451560715463970ull [H-THIN]
//   15935937615335005856ull -> 8712225159834374858ull [H-THIN]
//   16415296467281494110ull -> 3729496159990057708ull [H-THIN]
//   16803171265864625638ull -> 1612160720622215895ull [H-THIN]
//   10957401283361829601ull -> 5717348211442227590ull [H-THIN]
//   11252967136817419064ull -> 2472676727577223345ull [H-THIN]
//   4760661672048575327ull -> 8470082562618443630ull [H-THIN]
//   14915144339907298167ull -> 1840587632070777498ull [H-THIN]
//   575503570718308907ull -> 15629226293335228938ull [H-THIN]
//   5741952581690045810ull -> 2022458278016162571ull [H-THIN]
//   1055864288829102030ull -> 13820365368293950247ull [H-THIN]
//   16431710829567235323ull -> 7247005295497143736ull [H-THIN]
// expectation corrected (global exit children, kGroupsMag_rows, 33 of 40 values), because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4); the trades did not move; harvested with PINEFORGE_P4_HARVEST against main 700c5d24 (every old pin reproduced) and this tree:
//   17153420186503897123ull -> 12518735982232070919ull
//   11456037253658883689ull -> 1223152172506049125ull
//   14077157578456809561ull -> 9845564494336972661ull
//   1876187231412126066ull -> 11526870839216593854ull
//   7584349632232999827ull -> 7958391602730822631ull
//   12772103684118ull -> 2133862582598556578ull
//   13157147373266460055ull -> 15572018873280438995ull
//   6490629001336978734ull -> 1360631956313268626ull
//   1176706407849522005ull -> 7235221608098829673ull
//   5208174571215505949ull -> 2755460418256391217ull
//   17071647794496085499ull -> 14651029891397856239ull
//   2965608374461372368ull -> 8721929058696211101ull
//   259229827137108988ull -> 7881448469987546197ull
//   17260710127192181451ull -> 955137740828786878ull
//   6549896198799679268ull -> 1874783133415739205ull
//   5279834849193113775ull -> 9099199344924078830ull
//   10588095508092492904ull -> 10364030466305026009ull
//   4656739585812177996ull -> 15564618905768710145ull
//   13276070941979300526ull -> 14632478270570704127ull
//   4843070621691156340ull -> 558035531204599253ull
//   14074819260325058502ull -> 11005524605381043327ull
//   12751671947014392855ull -> 3437123898456226281ull
//   15852405633363321893ull -> 3317846914917814067ull
//   7053518707971088904ull -> 5951541785902752758ull
//   9399723714235314627ull -> 5521920914612412049ull
//   15921359042335171022ull -> 12806215140791639468ull
//   13466328171483187858ull -> 11834057617877442392ull
//   3230129781500106067ull -> 236321291498320537ull
//   5531959223917165545ull -> 15396353240144791575ull
//   10579750083708344055ull -> 8251373368095622237ull
//   1415069705906409020ull -> 5125697900456140010ull
//   213863451962614233ull -> 14649272716500212315ull
//   8643042297986607011ull -> 8217882536285449369ull
// expectation corrected (WIN-CX exit-scratch re-pin, kGroupsMag_rows, 40 of 40 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   2680312739779497464ull -> 9333340017059272510ull
//   822058034361535600ull -> 10740343567586130946ull
//   3962469670734696157ull -> 761711867402182195ull
//   17411473840245726690ull -> 4858982866205110196ull
//   5739216726257722739ull -> 6937251768460254608ull
//   4823834691276900811ull -> 8992098567490654036ull
//   14557402943266793758ull -> 16039289856896573843ull
//   12518735982232070919ull -> 4721363049456900569ull
//   1223152172506049125ull -> 15677517524138193091ull
//   9845564494336972661ull -> 15027746409700713471ull
//   11526870839216593854ull -> 16400750052895031292ull
//   7958391602730822631ull -> 3464637675352956281ull
//   2133862582598556578ull -> 8632979933203392288ull
//   15572018873280438995ull -> 10795082886529413181ull
//   1360631956313268626ull -> 7958718694143679828ull
//   7235221608098829673ull -> 13969262779951420541ull
//   2755460418256391217ull -> 12590019556809939357ull
//   14651029891397856239ull -> 13925699236309546279ull
//   8721929058696211101ull -> 13569936363236043550ull
//   7881448469987546197ull -> 6614647588518202722ull
//   955137740828786878ull -> 4184739594676036443ull
//   1874783133415739205ull -> 11180047043038708188ull
//   9099199344924078830ull -> 8438614597120978013ull
//   10364030466305026009ull -> 4492692281370673433ull
//   15564618905768710145ull -> 5029545202869787613ull
//   14632478270570704127ull -> 2303506498900791435ull
//   558035531204599253ull -> 16959795099190221237ull
//   11005524605381043327ull -> 13814770701874923783ull
//   3437123898456226281ull -> 1962237737486098863ull
//   3317846914917814067ull -> 12453630068240671689ull
//   5951541785902752758ull -> 13351962590816628784ull
//   5521920914612412049ull -> 2706442781770531474ull
//   12806215140791639468ull -> 17240247964204539977ull
//   11834057617877442392ull -> 11352244994219822301ull
//   236321291498320537ull -> 15627137596829276140ull
//   15396353240144791575ull -> 17066716863248503622ull
//   8251373368095622237ull -> 16978535939006273472ull
//   5125697900456140010ull -> 15811550898784070071ull
//   14649272716500212315ull -> 7518066987285278690ull
//   8217882536285449369ull -> 16300073900614754075ull
// expectation corrected (kGroupsMag_rows, 10 of 40 values, indices 30 to 39; kGroupsMag_final; kGroupsMag_trades, the exit price of the sixth and seventh trades, 100.5 -> 100.75), because engine commit 874624f6 (PR #1355, issue #1262) books a resting entry that has one level at that level when a later bar-magnifier sample crosses it strictly inside the bar; before it, the entry was booked at the crossing sample's price. Entry A's buy limit 100.75, placed on bar 25 and crossed inside bar 30 (open 101, low 100.5) by the low sample, now fills at 100.75, the price this scenario already books with the magnifier off (kGroups_trades); the receipt cursors (at_bar, folded), the other seven trades, and every trade's times and quantity did not move. The new values are this row's observed values from its failure print, the same observe() the harvest switch prints.
// TradingView side of the rule: tests/test_intraday_loss_synth_fill_point.cpp rows pb (a buy stop at 235) and pbx (a sell limit at 295), each a one-level entry crossed inside its bar on the low-to-high leg and booked at its level; both rows are marked there "measured on TradingView with owned scripts" (2026-12-04, 2026-12-05) and came in with the same commit. This re-pin applies that measured rule to a buy limit crossed on the way down to the low.
// no TradingView side for the pinned row itself: Groups is a synthetic 40-bar wave built in this file (wave(), groups()), not a chart, and its rows and final hash are broker-state hashes of this engine, which TradingView does not produce; the 13 other pinned rows of this table are unchanged by this note and are synthetic in the same way.
constexpr std::uint64_t kGroupsMag_rows[] = {
    13854895877588515602ull, 5762507463442421610ull, 4848269560919559739ull, 7031275704624825120ull,
    16922874215120100924ull, 11033945706549999609ull, 6141038858286663013ull, 11884600242226569366ull,
    11047418285644281384ull, 15148373758246965920ull, 11734786570108671507ull, 2912234494995760590ull,
    5506244475345381151ull, 6028974529782586446ull, 521732637076835964ull, 610869928521054605ull,
    841077137168104666ull, 15443172414402426940ull, 5951227921397944481ull, 12786643433712985112ull,
    3178630217945754704ull, 14909251138107197911ull, 3487028317647659151ull, 46253963205288227ull,
    17097981582010106394ull, 13818733233778966612ull, 337770428934109474ull, 3034511658403828064ull,
    7988102006001643772ull, 6082876236111074942ull, 12956532936099501917ull, 6832241768271108452ull,
    1478639959400601938ull, 9861451236668009942ull, 4704808893466619783ull, 14202549687019289641ull,
    7410255668245371839ull, 8874985455063253732ull, 7603140214166232813ull, 14608866999076498616ull,
};
constexpr std::uint64_t kGroupsMag_at_bar[] = {
    4ull, 0ull, 9ull, 0ull,
    16ull, 0ull, 21ull, 0ull,
    31ull, 0ull, 36ull, 0ull,
    42ull, 0ull, 53ull, 0ull,
    58ull, 0ull, 63ull, 0ull,
    70ull, 0ull, 75ull, 0ull,
    82ull, 0ull, 87ull, 0ull,
    92ull, 0ull, 107ull, 0ull,
    112ull, 0ull, 117ull, 0ull,
    127ull, 0ull, 132ull, 0ull,
    142ull, 0ull, 147ull, 0ull,
    152ull, 0ull, 161ull, 0ull,
    166ull, 0ull, 171ull, 0ull,
    178ull, 0ull, 183ull, 0ull,
    193ull, 0ull, 198ull, 0ull,
    206ull, 0ull, 217ull, 0ull,
    222ull, 0ull, 227ull, 0ull,
    234ull, 0ull, 239ull, 0ull,
    246ull, 0ull, 251ull, 0ull,
    256ull, 0ull, 264ull, 0ull,
};
constexpr std::uint64_t kGroupsMag_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    9ull, 0ull, 9ull, 0ull,
    16ull, 0ull, 16ull, 0ull,
    21ull, 0ull, 21ull, 0ull,
    31ull, 0ull, 31ull, 0ull,
    36ull, 0ull, 36ull, 0ull,
    42ull, 0ull, 42ull, 0ull,
    53ull, 0ull, 53ull, 0ull,
    58ull, 0ull, 58ull, 0ull,
    63ull, 0ull, 63ull, 0ull,
    70ull, 0ull, 70ull, 0ull,
    75ull, 0ull, 75ull, 0ull,
    82ull, 0ull, 82ull, 0ull,
    87ull, 0ull, 87ull, 0ull,
    92ull, 0ull, 92ull, 0ull,
    107ull, 0ull, 107ull, 0ull,
    112ull, 0ull, 112ull, 0ull,
    117ull, 0ull, 117ull, 0ull,
    127ull, 0ull, 127ull, 0ull,
    132ull, 0ull, 132ull, 0ull,
    142ull, 0ull, 142ull, 0ull,
    147ull, 0ull, 147ull, 0ull,
    152ull, 0ull, 152ull, 0ull,
    161ull, 0ull, 161ull, 0ull,
    166ull, 0ull, 166ull, 0ull,
    171ull, 0ull, 171ull, 0ull,
    178ull, 0ull, 178ull, 0ull,
    183ull, 0ull, 183ull, 0ull,
    193ull, 0ull, 193ull, 0ull,
    198ull, 0ull, 198ull, 0ull,
    206ull, 0ull, 206ull, 0ull,
    217ull, 0ull, 217ull, 0ull,
    222ull, 0ull, 222ull, 0ull,
    227ull, 0ull, 227ull, 0ull,
    234ull, 0ull, 234ull, 0ull,
    239ull, 0ull, 239ull, 0ull,
    246ull, 0ull, 246ull, 0ull,
    251ull, 0ull, 251ull, 0ull,
    256ull, 0ull, 256ull, 0ull,
    264ull, 0ull, 264ull, 0ull,
    264ull, 0ull,
};
// expectation corrected: kGroupsMag_final 8471333527175518852ull -> 17786987883651578348ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kGroupsMag_final 17786987883651578348ull -> 12557658352255323163ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kGroupsMag_final 12557658352255323163ull -> 16431710829567235323ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kGroupsMag_final 16431710829567235323ull -> 7247005295497143736ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (global exit children): kGroupsMag_final 8643042297986607011ull -> 8217882536285449369ull, because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4); the trades did not move; harvested with PINEFORGE_P4_HARVEST against main 700c5d24 (every old pin reproduced) and this tree
// expectation corrected (WIN-CX exit-scratch re-pin): kGroupsMag_final 8217882536285449369ull -> 16300073900614754075ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kGroupsMag_final = 14608866999076498616ull;
constexpr Trade kGroupsMag_trades[] = {
    // No TradingView reading covers the grouped buy's fill price between the open and low without finer bars; probe row.
    {1736121840000LL, 1736122020000LL, 102.25, 100.75, 1, 0},
    // No TradingView reading covers the remaining unit's entry price on that magnified buy without finer bars; probe row.
    {1736122020000LL, 1736122500000LL, 100.25, 100.5, 2, 0},
    // No TradingView reading covers whether the first slice of the magnified reduce pair enters at the open or the low; probe row.
    {1736122500000LL, 1736122800000LL, 100, 102.5, 1, 0},
    // No TradingView reading covers which entry price the second slice carries into close_all without finer bars; probe row.
    {1736122500000LL, 1736122980000LL, 100, 101, 1, 0},
    {1736122680000LL, 1736122980000LL, 101, 101, 2, 0},
    {1736123280000LL, 1736123400000LL, 102.25, 100.75, 1, 0},
    {1736123280000LL, 1736123400000LL, 102.75, 100.75, 1, 0},
    {1736123280000LL, 1736123460000LL, 102.75, 100.75, 1, 0},
    {1736123940000LL, 1736123940000LL, 100.5, 100.75, 2, 1},
};

// expectation corrected (kStopLimit_rows, 40 of 40 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   2951874735862626799ull -> 8489558650205257992ull
//   11001154575678754787ull -> 1294089400587576112ull
//   10191383546300744753ull -> 10408648325823307924ull
//   14335067750512523113ull -> 13057567868469817223ull
//   14634254702333820496ull -> 5124930489296941566ull
//   13727563301137820252ull -> 8032318101430847993ull
//   7732167413016711558ull -> 8806267729229901059ull
//   23989540955952803ull -> 8462655079904816236ull
//   17868341505123005444ull -> 10485881222165035635ull
//   8901216489246200621ull -> 14592593682418187518ull
//   7235870513229523578ull -> 16841726040197290805ull
//   14347351966641657743ull -> 6555602609672438232ull
//   15514857036218605458ull -> 14434623748445992455ull
//   3292206687046947377ull -> 14051566628621942990ull
//   11664433890693965409ull -> 8890352622069103778ull
//   12016486425273185683ull -> 853635413734509765ull
//   7858597352620855107ull -> 7483303061794291537ull
//   7409416796933497235ull -> 7121018970733460249ull
//   15475869289132129140ull -> 17005532270068863705ull
//   6794288551174200691ull -> 3402121060917503150ull
//   5047559130542054898ull -> 5065629011111772531ull
//   4592577991936859864ull -> 18363107041150180305ull
//   4145923563897710011ull -> 2087128851181154404ull
//   14084652476072856286ull -> 553307028252726773ull
//   4367276615515885720ull -> 12687692202466792159ull
//   4103383789594518773ull -> 15079180650406769633ull
//   4078016538705775748ull -> 15020015480588732124ull
//   12900085140413569457ull -> 15587580212155046753ull
//   281955135076910959ull -> 14103358619619938607ull
//   1219123596768957497ull -> 2757695372969081788ull
//   2593395659259851147ull -> 1983292994267332780ull
//   13366497277076464801ull -> 12780173733914770702ull
//   14903972582846578408ull -> 6533977571769018103ull
//   4655963223934593536ull -> 4622107224101528739ull
//   14602679593300513726ull -> 8283480650920382073ull
//   7172060859019788156ull -> 218931548665103213ull
//   10076308138673754946ull -> 16310980435283688031ull
//   2251278248701969261ull -> 18011553307993037888ull
//   7350541109135979421ull -> 9349597393465852520ull
//   2398349164106856788ull -> 3665904849405917965ull
// expectation corrected (v19-E, kStopLimit_rows, 40 of 40 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   8489558650205257992ull -> 4015678377754031763ull
//   1294089400587576112ull -> 9277256445902250361ull
//   10408648325823307924ull -> 7787615283403152830ull
//   13057567868469817223ull -> 9402632213295178026ull
//   5124930489296941566ull -> 15777447031447382573ull
//   8032318101430847993ull -> 1608910765213702288ull
//   8806267729229901059ull -> 8731220795971939073ull
//   8462655079904816236ull -> 5600775303740731350ull
//   10485881222165035635ull -> 6788919839149980292ull
//   14592593682418187518ull -> 17608363530245642196ull
//   16841726040197290805ull -> 18227871926589828513ull
//   6555602609672438232ull -> 9190871252466246446ull
//   14434623748445992455ull -> 13585156238110074232ull
//   14051566628621942990ull -> 4377935914087343184ull
//   8890352622069103778ull -> 484123207012063444ull
//   853635413734509765ull -> 16208949663969524763ull
//   7483303061794291537ull -> 12701173708241788309ull
//   7121018970733460249ull -> 15919837620478786311ull
//   17005532270068863705ull -> 7210516455815976589ull
//   3402121060917503150ull -> 10435577839346943286ull
//   5065629011111772531ull -> 16020477384123899678ull
//   18363107041150180305ull -> 6460320043547129038ull
//   2087128851181154404ull -> 2173034416395231487ull
//   553307028252726773ull -> 1745821339674292435ull
//   12687692202466792159ull -> 2929233302710984265ull
//   15079180650406769633ull -> 5366701996650499488ull
//   15020015480588732124ull -> 9271513753148892055ull
//   15587580212155046753ull -> 4539748013823005514ull
//   14103358619619938607ull -> 15991039173201268618ull
//   2757695372969081788ull -> 13840553339973172792ull
//   1983292994267332780ull -> 848639617528874544ull
//   12780173733914770702ull -> 3081441532474388176ull
//   6533977571769018103ull -> 16913374911412348286ull
//   4622107224101528739ull -> 3098179540339637900ull
//   8283480650920382073ull -> 16397906308196786061ull
//   218931548665103213ull -> 16552233276333719913ull
//   16310980435283688031ull -> 17559531532379237941ull
//   18011553307993037888ull -> 1600250331183838308ull
//   9349597393465852520ull -> 11097052730880109561ull
//   3665904849405917965ull -> 13378853722070711842ull
// expectation corrected (V19-FIX, kStopLimit_rows, 40 of 40 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   4015678377754031763ull -> 4402211772532359251ull
//   9277256445902250361ull -> 5449557300220864793ull
//   7787615283403152830ull -> 2575787073227669374ull
//   9402632213295178026ull -> 9938418473191636202ull
//   15777447031447382573ull -> 10058127381824367565ull
//   1608910765213702288ull -> 1315470856055524560ull
//   8731220795971939073ull -> 15263698702667167777ull
//   5600775303740731350ull -> 13220310601440668918ull
//   6788919839149980292ull -> 15409637845860903908ull
//   17608363530245642196ull -> 6446798858981198964ull
//   18227871926589828513ull -> 10451839227886399841ull
//   9190871252466246446ull -> 11816001997725235374ull
//   13585156238110074232ull -> 1932657111780796664ull
//   4377935914087343184ull -> 5608877402063171472ull
//   484123207012063444ull -> 4816751693073396948ull
//   16208949663969524763ull -> 406036428804793947ull
//   12701173708241788309ull -> 8411172447822998997ull
//   15919837620478786311ull -> 9566812430047964551ull
//   7210516455815976589ull -> 7047212701932505101ull
//   10435577839346943286ull -> 12944086715960255318ull
//   16020477384123899678ull -> 2932986234293574878ull
//   6460320043547129038ull -> 3851484164654454670ull
//   2173034416395231487ull -> 5793783382051423327ull
//   1745821339674292435ull -> 17080321546688673331ull
//   2929233302710984265ull -> 15357710425425554761ull
//   5366701996650499488ull -> 17224699499285056096ull
//   9271513753148892055ull -> 10136441707663244279ull
//   4539748013823005514ull -> 17829354381425508170ull
//   15991039173201268618ull -> 12155373643870828842ull
//   13840553339973172792ull -> 10715131222481220760ull
//   848639617528874544ull -> 4867968313932752304ull
//   3081441532474388176ull -> 4064453165671217168ull
//   16913374911412348286ull -> 1769313611189948830ull
//   3098179540339637900ull -> 4504345708664910252ull
//   16397906308196786061ull -> 782093603809331885ull
//   16552233276333719913ull -> 18267060294147680041ull
//   17559531532379237941ull -> 2944439646726608949ull
//   1600250331183838308ull -> 2477382922949126500ull
//   11097052730880109561ull -> 9214756763675162553ull
//   13378853722070711842ull -> 6336494971372918338ull
// expectation corrected (INT26 v19 hash re-pin, kStopLimit_rows, 40 of 40 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   4402211772532359251ull -> 10950004051556324382ull [H-THIN]
//   5449557300220864793ull -> 14490347146816688448ull [H-THIN]
//   2575787073227669374ull -> 17137431077388642227ull [H-THIN]
//   9938418473191636202ull -> 2067378368474728109ull [H-THIN]
//   10058127381824367565ull -> 11488424314019716432ull [H-THIN]
//   1315470856055524560ull -> 8954327035592863039ull [H-THIN]
//   15263698702667167777ull -> 7512665423720105326ull [H-THIN]
//   13220310601440668918ull -> 4187947268963235259ull [H-THIN]
//   15409637845860903908ull -> 2913839783495075163ull [H-THIN]
//   6446798858981198964ull -> 17362053743420220567ull [H-THIN]
//   10451839227886399841ull -> 18277069102810285906ull [H-THIN]
//   11816001997725235374ull -> 6966128010082440393ull [H-THIN]
//   1932657111780796664ull -> 343766021385529931ull [H-THIN]
//   5608877402063171472ull -> 14896797560397420035ull [H-THIN]
//   4816751693073396948ull -> 17434159485109243471ull [H-THIN]
//   406036428804793947ull -> 6133926189978579814ull [H-THIN]
//   8411172447822998997ull -> 13535889090349139748ull [H-THIN]
//   9566812430047964551ull -> 7154291922301271050ull [H-THIN]
//   7047212701932505101ull -> 12262784895722576372ull [H-THIN]
//   12944086715960255318ull -> 12762159079513717323ull [H-THIN]
//   2932986234293574878ull -> 6211630995163031141ull [H-THIN]
//   3851484164654454670ull -> 15698793793400314809ull [H-THIN]
//   5793783382051423327ull -> 9224825516139358046ull [H-THIN]
//   17080321546688673331ull -> 3897555601472887486ull [H-THIN]
//   15357710425425554761ull -> 7742563012562507868ull [H-THIN]
//   17224699499285056096ull -> 6030704080576753327ull [H-THIN]
//   10136441707663244279ull -> 1172792760249453492ull [H-THIN]
//   17829354381425508170ull -> 215530794059409427ull [H-THIN]
//   12155373643870828842ull -> 1515537412314014355ull [H-THIN]
//   10715131222481220760ull -> 8129234433613561553ull [H-THIN]
//   4867968313932752304ull -> 7238089528421731329ull [H-THIN]
//   4064453165671217168ull -> 9745351952936386365ull [H-THIN]
//   1769313611189948830ull -> 14384312445426600067ull [H-THIN]
//   4504345708664910252ull -> 6198847811909310381ull [H-THIN]
//   782093603809331885ull -> 11872127846069280170ull [H-THIN]
//   18267060294147680041ull -> 6744981219021824364ull [H-THIN]
//   2944439646726608949ull -> 6655913456858325688ull [H-THIN]
//   2477382922949126500ull -> 17554715975906318531ull [H-THIN]
//   9214756763675162553ull -> 542461356767618432ull [H-THIN]
//   6336494971372918338ull -> 13852676117274540777ull [H-THIN]
// expectation corrected (global exit children, kStopLimit_rows, 32 of 40 values), because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4); the trades did not move; harvested with PINEFORGE_P4_HARVEST against main 700c5d24 (every old pin reproduced) and this tree:
//   2913839783495075163ull -> 14595549084140170328ull
//   17362053743420220567ull -> 1581395817893091580ull
//   18277069102810285906ull -> 11410192425024999841ull
//   6966128010082440393ull -> 11457876279152957222ull
//   343766021385529931ull -> 12461986552251932532ull
//   8737535290161095366ull -> 17777590018582666493ull
//   3624930207816781150ull -> 8600220061662448849ull
//   6133926189978579814ull -> 10711640196668875169ull
//   13535889090349139748ull -> 16229592456134753539ull
//   7154291922301271050ull -> 11034155503303306933ull
//   13948611925394526661ull -> 10202696296980495238ull
//   18113377713059116506ull -> 16390349085492016929ull
//   6211630995163031141ull -> 9861292596892019874ull
//   15698793793400314809ull -> 74310317872490614ull
//   9224825516139358046ull -> 8801362110384387433ull
//   3897555601472887486ull -> 17437362218938978541ull
//   7742563012562507868ull -> 912814660021556687ull
//   6030704080576753327ull -> 3347566321097334404ull
//   1172792760249453492ull -> 9923860740155265915ull
//   215530794059409427ull -> 4260146864731868972ull
//   1515537412314014355ull -> 146852036750082796ull
//   8864479424312686072ull -> 14223469951543664455ull
//   7238089528421731329ull -> 7519157192684898030ull
//   9745351952936386365ull -> 1279858048223236814ull
//   14384312445426600067ull -> 11359532231799387244ull
//   6198847811909310381ull -> 8061458163996660402ull
//   11872127846069280170ull -> 1373787264800152645ull
//   6744981219021824364ull -> 15240021524745322867ull
//   6655913456858325688ull -> 15184230939220850023ull
//   17554715975906318531ull -> 4250086723006442112ull
//   542461356767618432ull -> 12112891167353665607ull
//   13852676117274540777ull -> 16213077471779160114ull
// expectation corrected (WIN-CX exit-scratch re-pin, kStopLimit_rows, 40 of 40 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   10950004051556324382ull -> 7834133358105407988ull
//   14490347146816688448ull -> 2297169984196157721ull
//   17137431077388642227ull -> 1488279234374069146ull
//   16572291607211202616ull -> 14357985657591133957ull
//   14716844791625804409ull -> 4827650923263693886ull
//   8954327035592863039ull -> 5377791743362322929ull
//   7512665423720105326ull -> 7911501673903642928ull
//   4187947268963235259ull -> 11242146317281812457ull
//   14595549084140170328ull -> 16355317449787363179ull
//   1581395817893091580ull -> 12276734316692354545ull
//   11410192425024999841ull -> 9777788323926914265ull
//   11457876279152957222ull -> 13863245483593945393ull
//   12461986552251932532ull -> 14810957680593595871ull
//   17777590018582666493ull -> 10792671110943287238ull
//   8600220061662448849ull -> 275188602008727884ull
//   10711640196668875169ull -> 13479737752128217479ull
//   16229592456134753539ull -> 2071673434690772673ull
//   11034155503303306933ull -> 6188738663162188119ull
//   10202696296980495238ull -> 651408173973523571ull
//   16390349085492016929ull -> 8916555649648503926ull
//   9861292596892019874ull -> 2916701083408564004ull
//   74310317872490614ull -> 12110892724502087880ull
//   8801362110384387433ull -> 878567196462148623ull
//   17437362218938978541ull -> 1256109867154731783ull
//   912814660021556687ull -> 3507602767883453237ull
//   3347566321097334404ull -> 3427117090496490235ull
//   9923860740155265915ull -> 6270265756976924396ull
//   4260146864731868972ull -> 12409430225014510615ull
//   146852036750082796ull -> 15012997046222313111ull
//   14223469951543664455ull -> 9324841204482577154ull
//   7519157192684898030ull -> 5887247344878182456ull
//   1279858048223236814ull -> 810846030881086696ull
//   11359532231799387244ull -> 13369134821398815394ull
//   8061458163996660402ull -> 11312481633686008004ull
//   1373787264800152645ull -> 11438106375496175431ull
//   15240021524745322867ull -> 12362218264919004691ull
//   15184230939220850023ull -> 8071894870728471991ull
//   4250086723006442112ull -> 14135083682979491180ull
//   12112891167353665607ull -> 14360962045329466992ull
//   16213077471779160114ull -> 8625838067687486383ull
constexpr std::uint64_t kStopLimit_rows[] = {
    3755857182648082589ull, 13764176290622273676ull, 4262327834028491690ull, 4151584407946828915ull,
    8397022486991699306ull, 4507471181348686732ull, 18282747774214986931ull, 9586046946270241651ull,
    17162314788527682681ull, 7374519648103071026ull, 15590422667214853496ull, 12577593314660827918ull,
    17645784753244112269ull, 12174392713718339108ull, 17524011940903770280ull, 9335140853018683058ull,
    1601007511266108206ull, 885692707840496665ull, 9825078956118056665ull, 8460879273334778522ull,
    2237341248274740369ull, 13394335472563861339ull, 5888491669786878665ull, 2124327843259215177ull,
    4192805780184768958ull, 5968402024633009038ull, 8930602479485678919ull, 1776253513141965253ull,
    10950627188190562421ull, 4166197281242951325ull, 14644732777120214825ull, 824814666086370723ull,
    3392736582625672332ull, 2928205018119042386ull, 17575200445466093536ull, 12859377586564656034ull,
    17384136062277525140ull, 1600340800882017862ull, 16765515209841755482ull, 15902930017414016872ull,
};
constexpr std::uint64_t kStopLimit_at_bar[] = {
    4ull, 0ull, 13ull, 11ull,
    18ull, 11ull, 26ull, 23ull,
    31ull, 23ull, 40ull, 36ull,
    46ull, 36ull, 51ull, 36ull,
    59ull, 56ull, 64ull, 56ull,
    74ull, 70ull, 83ull, 81ull,
    88ull, 81ull, 96ull, 93ull,
    101ull, 93ull, 110ull, 106ull,
    116ull, 106ull, 122ull, 106ull,
    132ull, 129ull, 137ull, 129ull,
    146ull, 142ull, 152ull, 142ull,
    157ull, 142ull, 165ull, 162ull,
    170ull, 162ull, 180ull, 176ull,
    189ull, 187ull, 194ull, 187ull,
    200ull, 187ull, 207ull, 205ull,
    216ull, 212ull, 222ull, 212ull,
    227ull, 212ull, 235ull, 232ull,
    242ull, 242ull, 251ull, 247ull,
    257ull, 247ull, 262ull, 247ull,
    270ull, 267ull, 275ull, 267ull,
};
constexpr std::uint64_t kStopLimit_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    13ull, 11ull, 13ull, 11ull,
    18ull, 11ull, 18ull, 11ull,
    26ull, 23ull, 26ull, 23ull,
    31ull, 23ull, 31ull, 23ull,
    40ull, 36ull, 40ull, 36ull,
    46ull, 36ull, 46ull, 36ull,
    51ull, 36ull, 51ull, 36ull,
    59ull, 56ull, 59ull, 56ull,
    64ull, 56ull, 64ull, 56ull,
    74ull, 70ull, 74ull, 70ull,
    83ull, 81ull, 83ull, 81ull,
    88ull, 81ull, 88ull, 81ull,
    96ull, 93ull, 96ull, 93ull,
    101ull, 93ull, 101ull, 93ull,
    110ull, 106ull, 110ull, 106ull,
    116ull, 106ull, 116ull, 106ull,
    122ull, 106ull, 122ull, 106ull,
    132ull, 129ull, 132ull, 129ull,
    137ull, 129ull, 137ull, 129ull,
    146ull, 142ull, 146ull, 142ull,
    152ull, 142ull, 152ull, 142ull,
    157ull, 142ull, 157ull, 142ull,
    165ull, 162ull, 165ull, 162ull,
    170ull, 162ull, 170ull, 162ull,
    180ull, 176ull, 180ull, 176ull,
    189ull, 187ull, 189ull, 187ull,
    194ull, 187ull, 194ull, 187ull,
    200ull, 187ull, 200ull, 187ull,
    207ull, 205ull, 207ull, 205ull,
    216ull, 212ull, 216ull, 212ull,
    222ull, 212ull, 222ull, 212ull,
    227ull, 212ull, 227ull, 212ull,
    235ull, 232ull, 235ull, 232ull,
    242ull, 242ull, 242ull, 242ull,
    251ull, 247ull, 251ull, 247ull,
    257ull, 247ull, 257ull, 247ull,
    262ull, 247ull, 262ull, 247ull,
    270ull, 267ull, 270ull, 267ull,
    275ull, 267ull, 275ull, 267ull,
    275ull, 267ull,
};
// expectation corrected: kStopLimit_final 2398349164106856788ull -> 3665904849405917965ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kStopLimit_final 3665904849405917965ull -> 13378853722070711842ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kStopLimit_final 13378853722070711842ull -> 6336494971372918338ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kStopLimit_final 6336494971372918338ull -> 13852676117274540777ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (global exit children): kStopLimit_final 13852676117274540777ull -> 16213077471779160114ull, because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4); the trades did not move; harvested with PINEFORGE_P4_HARVEST against main 700c5d24 (every old pin reproduced) and this tree
// expectation corrected (WIN-CX exit-scratch re-pin): kStopLimit_final 16213077471779160114ull -> 8625838067687486383ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kStopLimit_final = 15902930017414016872ull;
constexpr Trade kStopLimit_trades[] = {
    {1736121660000LL, 1736121780000LL, 100.5, 101.5, 1, 0},
    {1736121660000LL, 1736121900000LL, 100.5, 102, 1, 0},
    {1736122080000LL, 1736122200000LL, 100.5, 101.25, 1, 0},
    {1736122260000LL, 1736122380000LL, 101.75, 101.75, 1, 0},
    {1736122260000LL, 1736122500000LL, 101.75, 100.5, 1, 0},
    {1736122680000LL, 1736122680000LL, 101, 101, 1, 0},
    {1736122680000LL, 1736122800000LL, 101, 102.5, 1, 0},
    {1736122980000LL, 1736123100000LL, 101, 100.75, 1, 0},
    {1736123160000LL, 1736123340000LL, 101.25, 101.5, 1, 0},
    {1736123160000LL, 1736123400000LL, 101.25, 101, 1, 0},
    // Derived from rule 13 (machine play): SO sells at bar 33's open; SL arms at 101.75 and buys two at bar 34's close.
    {1736123580000LL, 1736123640000LL, 100.5, 101.5, 1, 0},
    // Derived from rule 16 (machine play): one unit covers SO and the other opens a long that close_all sells at 102.
    {1736123640000LL, 1736123700000LL, 101.5, 102, 1, 0},
    {1736123880000LL, 1736123940000LL, 101.5, 100.75, 1, 1},
};

// expectation corrected (kStopLimitMag_rows, 40 of 40 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   3071528743731228315ull -> 12808919558760628660ull
//   7258651364804367398ull -> 1207316483359579033ull
//   7486144511252133314ull -> 4830106941319808031ull
//   1582607639630276898ull -> 4965860037920453570ull
//   3912714334640130040ull -> 10301076739317003984ull
//   10350628649333593370ull -> 5256643799696163180ull
//   9610457796405522380ull -> 14302673143861015358ull
//   4735484248822351545ull -> 4214308854242544203ull
//   17985911883515246495ull -> 6891214080784647525ull
//   14587725504656417022ull -> 5481401984989317420ull
//   40587139107344708ull -> 2546411593723775602ull
//   12157425683486083212ull -> 11076427695465349658ull
//   4136262435518675809ull -> 14604478211865393435ull
//   11923948587649127704ull -> 10441538420441446291ull
//   13066766983873203623ull -> 9745862717817944472ull
//   8430510488884878543ull -> 3957751200288033340ull
//   6931158058249735583ull -> 16843011464146841988ull
//   14505397101271770969ull -> 983828942721255196ull
//   16948063981554240553ull -> 1563629151903713594ull
//   13179954867246450550ull -> 15723186956609005545ull
//   9619984798924275601ull -> 5739085897818355485ull
//   14816304356761126499ull -> 9382643802341384815ull
//   11174136321351017738ull -> 14791511637869771770ull
//   6122884029815252026ull -> 1774502089806014214ull
//   14475038542198212591ull -> 3672468344554770191ull
//   17508186509023868181ull -> 9611641127168107032ull
//   285359117151198207ull -> 14264580171458586538ull
//   5315188594079872620ull -> 9855544492606044437ull
//   285202672923262241ull -> 15730083263451904656ull
//   5676964413179149390ull -> 12593008551508099760ull
//   2869944872687428965ull -> 6855239799020199958ull
//   1652949297200660571ull -> 15410865740197705624ull
//   13328843611540452942ull -> 14288704793329662189ull
//   1785519173963430584ull -> 8467709495611650267ull
//   3592185367493285450ull -> 8683892863737197217ull
//   6323004311246936550ull -> 9575704921439852097ull
//   1930593130638938736ull -> 7548568278893870919ull
//   17276396963236457283ull -> 4812994545824716644ull
//   10902255900630077694ull -> 7351634746524896233ull
//   3006349506749355420ull -> 15015254700001776595ull
// expectation corrected (v19-E, kStopLimitMag_rows, 40 of 40 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   12808919558760628660ull -> 1426413119368727739ull
//   1207316483359579033ull -> 11729774567786367716ull
//   4830106941319808031ull -> 14624533615872801840ull
//   4965860037920453570ull -> 10980939852557468738ull
//   10301076739317003984ull -> 4981677886757282483ull
//   5256643799696163180ull -> 7056152781752200150ull
//   14302673143861015358ull -> 222204814676374947ull
//   4214308854242544203ull -> 7215345707064513231ull
//   6891214080784647525ull -> 12693358032236412920ull
//   5481401984989317420ull -> 3137132028661502508ull
//   2546411593723775602ull -> 12339842671295629499ull
//   11076427695465349658ull -> 10538758131920122431ull
//   14604478211865393435ull -> 13851917084666735043ull
//   10441538420441446291ull -> 13459118864209887574ull
//   9745862717817944472ull -> 7161694476307517243ull
//   3957751200288033340ull -> 14598182289160501452ull
//   16843011464146841988ull -> 8829564412694297346ull
//   983828942721255196ull -> 15975791651856127856ull
//   1563629151903713594ull -> 4147368694952482168ull
//   15723186956609005545ull -> 17133134770366795920ull
//   5739085897818355485ull -> 9213888144382479152ull
//   9382643802341384815ull -> 4003628671076185617ull
//   14791511637869771770ull -> 10964253458288959331ull
//   1774502089806014214ull -> 6180087392066919114ull
//   3672468344554770191ull -> 9070734654282114891ull
//   9611641127168107032ull -> 4908014039146416295ull
//   14264580171458586538ull -> 4046059271741912732ull
//   9855544492606044437ull -> 2049239309329407579ull
//   15730083263451904656ull -> 15583436013445152044ull
//   12593008551508099760ull -> 3810321856910520893ull
//   6855239799020199958ull -> 5617254463899745622ull
//   15410865740197705624ull -> 16003016603397951197ull
//   14288704793329662189ull -> 8704315988438976676ull
//   8467709495611650267ull -> 1726448424722868060ull
//   8683892863737197217ull -> 16728008101916756905ull
//   9575704921439852097ull -> 8640413929875652210ull
//   7548568278893870919ull -> 15589794694703369101ull
//   4812994545824716644ull -> 10084593582520942716ull
//   7351634746524896233ull -> 7804430760616484748ull
//   15015254700001776595ull -> 12421926773651986280ull
// expectation corrected (V19-FIX, kStopLimitMag_rows, 40 of 40 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   1426413119368727739ull -> 11157594904456853627ull
//   11729774567786367716ull -> 8401675850175966532ull
//   14624533615872801840ull -> 14768083129611579792ull
//   10980939852557468738ull -> 2813084369439848034ull
//   4981677886757282483ull -> 680081896452532403ull
//   7056152781752200150ull -> 3114044039354922134ull
//   222204814676374947ull -> 18101581505709266307ull
//   7215345707064513231ull -> 3765585083570211695ull
//   12693358032236412920ull -> 5126585860831024376ull
//   3137132028661502508ull -> 15762785015022297388ull
//   12339842671295629499ull -> 14002286754420941147ull
//   10538758131920122431ull -> 9222864100890729823ull
//   13851917084666735043ull -> 6646548798123240355ull
//   13459118864209887574ull -> 6473759346034722294ull
//   7161694476307517243ull -> 12710876809005991003ull
//   14598182289160501452ull -> 3124661257347549740ull
//   8829564412694297346ull -> 2631460917473729378ull
//   15975791651856127856ull -> 6218399147747637008ull
//   4147368694952482168ull -> 7885746142563048312ull
//   17133134770366795920ull -> 7465774284363189296ull
//   9213888144382479152ull -> 15336532554253228688ull
//   4003628671076185617ull -> 3052942228447511665ull
//   10964253458288959331ull -> 11131484997342707171ull
//   6180087392066919114ull -> 12129492814419792298ull
//   9070734654282114891ull -> 16582911731330051275ull
//   4908014039146416295ull -> 14696325906442206119ull
//   4046059271741912732ull -> 13365743854012499388ull
//   2049239309329407579ull -> 271739893287090075ull
//   15583436013445152044ull -> 1688196853701772460ull
//   3810321856910520893ull -> 1042572030152166013ull
//   5617254463899745622ull -> 18233864280626554198ull
//   16003016603397951197ull -> 14647413247529149725ull
//   8704315988438976676ull -> 4738394210991551364ull
//   1726448424722868060ull -> 10052202710057429660ull
//   16728008101916756905ull -> 3980637583370132169ull
//   8640413929875652210ull -> 11984610609265407890ull
//   15589794694703369101ull -> 17391162522930315245ull
//   10084593582520942716ull -> 17028258441606210396ull
//   7804430760616484748ull -> 8328930773731943340ull
//   12421926773651986280ull -> 9254963348917194152ull
// expectation corrected (INT26 v19 hash re-pin, kStopLimitMag_rows, 40 of 40 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   11157594904456853627ull -> 12049254652408164286ull [H-THIN]
//   8401675850175966532ull -> 7170364698800146161ull [H-THIN]
//   14768083129611579792ull -> 16063150345282688529ull [H-THIN]
//   2813084369439848034ull -> 2375247605653847437ull [H-THIN]
//   680081896452532403ull -> 5989703757491448050ull [H-THIN]
//   3114044039354922134ull -> 7325059507104947563ull [H-THIN]
//   18101581505709266307ull -> 4110843077158619028ull [H-THIN]
//   3765585083570211695ull -> 8512043085829177902ull [H-THIN]
//   5126585860831024376ull -> 11976516818017786813ull [H-THIN]
//   15762785015022297388ull -> 8000889795845112059ull [H-THIN]
//   14002286754420941147ull -> 3812031270016354768ull [H-THIN]
//   9222864100890729823ull -> 13171068499659342452ull [H-THIN]
//   6646548798123240355ull -> 2834570042813630280ull [H-THIN]
//   6473759346034722294ull -> 612293012859052373ull [H-THIN]
//   12710876809005991003ull -> 941008970127083544ull [H-THIN]
//   3124661257347549740ull -> 12868627571096102339ull [H-THIN]
//   2631460917473729378ull -> 13282802570212513971ull [H-THIN]
//   6218399147747637008ull -> 3990088271426726433ull [H-THIN]
//   7885746142563048312ull -> 15805224658207253271ull [H-THIN]
//   7465774284363189296ull -> 4861907005886599783ull [H-THIN]
//   15336532554253228688ull -> 5606595334476947895ull [H-THIN]
//   3052942228447511665ull -> 16715759077213701098ull [H-THIN]
//   11131484997342707171ull -> 17047719425359875908ull [H-THIN]
//   12129492814419792298ull -> 8426786106325009307ull [H-THIN]
//   16582911731330051275ull -> 15538761259524269350ull [H-THIN]
//   14696325906442206119ull -> 14720303962652891230ull [H-THIN]
//   13365743854012499388ull -> 6644795815053845919ull [H-THIN]
//   271739893287090075ull -> 13567799877554087198ull [H-THIN]
//   1688196853701772460ull -> 303066552358707847ull [H-THIN]
//   1042572030152166013ull -> 1144887452290110514ull [H-THIN]
//   18233864280626554198ull -> 17215798505737563325ull [H-THIN]
//   14647413247529149725ull -> 13389121371815587728ull [H-THIN]
//   4738394210991551364ull -> 10590670751038194751ull [H-THIN]
//   10052202710057429660ull -> 16401520297421927605ull [H-THIN]
//   3980637583370132169ull -> 1764458890420715860ull [H-THIN]
//   11984610609265407890ull -> 15454338180826410585ull [H-THIN]
//   17391162522930315245ull -> 10945801551956678372ull [H-THIN]
//   17028258441606210396ull -> 13245700179032171137ull [H-THIN]
//   8328930773731943340ull -> 14239530769682782007ull [H-THIN]
//   9254963348917194152ull -> 4769056648897025171ull [H-THIN]
// expectation corrected (global exit children, kStopLimitMag_rows, 32 of 40 values), because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4); the trades did not move; harvested with PINEFORGE_P4_HARVEST against main 700c5d24 (every old pin reproduced) and this tree:
//   11976516818017786813ull -> 11682805079881776674ull
//   8000889795845112059ull -> 16176217720681329052ull
//   3812031270016354768ull -> 199708672735336619ull
//   13171068499659342452ull -> 3460953804079498703ull
//   2834570042813630280ull -> 8316411251410053203ull
//   2836736203642368832ull -> 17940243266413628003ull
//   13392066916564678809ull -> 13555082112051044438ull
//   12868627571096102339ull -> 3668301806774385484ull
//   13282802570212513971ull -> 13845765962847394948ull
//   3990088271426726433ull -> 11425025422904119938ull
//   2840451963065699294ull -> 5601207001734833357ull
//   7535631320516411386ull -> 4963624586156771761ull
//   5606595334476947895ull -> 11690440949989448060ull
//   16715759077213701098ull -> 18331869359030931321ull
//   17047719425359875908ull -> 9062725399179241703ull
//   8426786106325009307ull -> 5605439200187066068ull
//   15538761259524269350ull -> 7741847483059176545ull
//   14720303962652891230ull -> 1615859668108756585ull
//   6644795815053845919ull -> 10519401014267031272ull
//   13567799877554087198ull -> 16422811404503903585ull
//   303066552358707847ull -> 5076797268227214416ull
//   7117207502541194771ull -> 12334306014404960188ull
//   17215798505737563325ull -> 2972948639656542242ull
//   13389121371815587728ull -> 12604189961734943427ull
//   10590670751038194751ull -> 1633939950243093580ull
//   16401520297421927605ull -> 14889364224483798014ull
//   1764458890420715860ull -> 4959858699924302995ull
//   15454338180826410585ull -> 14704747775010143022ull
//   10945801551956678372ull -> 6491396245789878467ull
//   13245700179032171137ull -> 16197131958124679066ull
//   14239530769682782007ull -> 10096172313512920984ull
//   4769056648897025171ull -> 11244693855505198624ull
// expectation corrected (WIN-CX exit-scratch re-pin, kStopLimitMag_rows, 40 of 40 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   12049254652408164286ull -> 14837913503791911704ull
//   7170364698800146161ull -> 10094176127393697796ull
//   16063150345282688529ull -> 2747951870801992424ull
//   3599858653149097876ull -> 6846474832887119421ull
//   8320568259305114859ull -> 14364770808618761144ull
//   7325059507104947563ull -> 3076913558057338953ull
//   4110843077158619028ull -> 18382503402242863338ull
//   8512043085829177902ull -> 4529669715458186376ull
//   11682805079881776674ull -> 15152837019111776893ull
//   16176217720681329052ull -> 4064775606936888997ull
//   199708672735336619ull -> 12990546198152862459ull
//   3460953804079498703ull -> 12255559025432749140ull
//   8316411251410053203ull -> 1283618898122840528ull
//   17940243266413628003ull -> 7840014979570720176ull
//   13555082112051044438ull -> 13839413571509460851ull
//   3668301806774385484ull -> 8035165786578796366ull
//   13845765962847394948ull -> 14553280264539373014ull
//   11425025422904119938ull -> 3005599186684272068ull
//   5601207001734833357ull -> 11329051728903173568ull
//   4963624586156771761ull -> 18223861346691357110ull
//   11690440949989448060ull -> 7134440327829062810ull
//   18331869359030931321ull -> 2435260968508957587ull
//   9062725399179241703ull -> 15382348007055507061ull
//   5605439200187066068ull -> 10544252203387547558ull
//   7741847483059176545ull -> 15514585720076963139ull
//   1615859668108756585ull -> 5963365680343882298ull
//   10519401014267031272ull -> 7940215925889112227ull
//   16422811404503903585ull -> 2423682491592827102ull
//   5076797268227214416ull -> 8111255681706220067ull
//   12334306014404960188ull -> 14865768800469142773ull
//   2972948639656542242ull -> 17808469581961890372ull
//   12604189961734943427ull -> 8630279304703827365ull
//   1633939950243093580ull -> 10499323268981795626ull
//   14889364224483798014ull -> 7150466150649656380ull
//   4959858699924302995ull -> 12447018108232708845ull
//   14704747775010143022ull -> 5047219361537772030ull
//   6491396245789878467ull -> 14080717623225807383ull
//   16197131958124679066ull -> 2691643157278194798ull
//   10096172313512920984ull -> 6764341674226879823ull
//   11244693855505198624ull -> 14820437606442785893ull
constexpr std::uint64_t kStopLimitMag_rows[] = {
    4610164648071316481ull, 12329583478808490293ull, 3599047290520119912ull, 1550671642353139711ull,
    7731704350643463428ull, 12297705437409165789ull, 13567928646366845820ull, 2066765754087708927ull,
    6861599920733098726ull, 5708288760657493771ull, 4720475620422407187ull, 7485965203049079034ull,
    9460137376709945431ull, 16471743978734492615ull, 5721145814723566938ull, 1826757354057958778ull,
    11808203865212570564ull, 9197193678792448531ull, 4009043765352759943ull, 2394989266593252667ull,
    16731329007445904130ull, 12694219894567335117ull, 11754947844521516022ull, 10522578619814552217ull,
    2831638501992078733ull, 2457766821260283586ull, 5290822613873099001ull, 1728337957449948473ull,
    16799208586967745120ull, 5889239449081398399ull, 17117743566773422544ull, 7817985161621382635ull,
    14111599619687207537ull, 7432739528953329583ull, 16670135106709718883ull, 9983059637539584578ull,
    15022985140607114493ull, 1425956832680129889ull, 13998963283097279520ull, 15148419567905537607ull,
};
constexpr std::uint64_t kStopLimitMag_at_bar[] = {
    4ull, 0ull, 13ull, 0ull,
    18ull, 0ull, 26ull, 0ull,
    31ull, 0ull, 40ull, 0ull,
    46ull, 0ull, 51ull, 0ull,
    59ull, 0ull, 64ull, 0ull,
    74ull, 0ull, 83ull, 0ull,
    88ull, 0ull, 96ull, 0ull,
    101ull, 0ull, 110ull, 0ull,
    116ull, 0ull, 122ull, 0ull,
    132ull, 0ull, 137ull, 0ull,
    146ull, 0ull, 152ull, 0ull,
    157ull, 0ull, 165ull, 0ull,
    170ull, 0ull, 180ull, 0ull,
    189ull, 0ull, 194ull, 0ull,
    200ull, 0ull, 207ull, 0ull,
    216ull, 0ull, 222ull, 0ull,
    227ull, 0ull, 235ull, 0ull,
    242ull, 0ull, 251ull, 0ull,
    257ull, 0ull, 262ull, 0ull,
    270ull, 0ull, 275ull, 0ull,
};
constexpr std::uint64_t kStopLimitMag_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    13ull, 0ull, 13ull, 0ull,
    18ull, 0ull, 18ull, 0ull,
    26ull, 0ull, 26ull, 0ull,
    31ull, 0ull, 31ull, 0ull,
    40ull, 0ull, 40ull, 0ull,
    46ull, 0ull, 46ull, 0ull,
    51ull, 0ull, 51ull, 0ull,
    59ull, 0ull, 59ull, 0ull,
    64ull, 0ull, 64ull, 0ull,
    74ull, 0ull, 74ull, 0ull,
    83ull, 0ull, 83ull, 0ull,
    88ull, 0ull, 88ull, 0ull,
    96ull, 0ull, 96ull, 0ull,
    101ull, 0ull, 101ull, 0ull,
    110ull, 0ull, 110ull, 0ull,
    116ull, 0ull, 116ull, 0ull,
    122ull, 0ull, 122ull, 0ull,
    132ull, 0ull, 132ull, 0ull,
    137ull, 0ull, 137ull, 0ull,
    146ull, 0ull, 146ull, 0ull,
    152ull, 0ull, 152ull, 0ull,
    157ull, 0ull, 157ull, 0ull,
    165ull, 0ull, 165ull, 0ull,
    170ull, 0ull, 170ull, 0ull,
    180ull, 0ull, 180ull, 0ull,
    189ull, 0ull, 189ull, 0ull,
    194ull, 0ull, 194ull, 0ull,
    200ull, 0ull, 200ull, 0ull,
    207ull, 0ull, 207ull, 0ull,
    216ull, 0ull, 216ull, 0ull,
    222ull, 0ull, 222ull, 0ull,
    227ull, 0ull, 227ull, 0ull,
    235ull, 0ull, 235ull, 0ull,
    242ull, 0ull, 242ull, 0ull,
    251ull, 0ull, 251ull, 0ull,
    257ull, 0ull, 257ull, 0ull,
    262ull, 0ull, 262ull, 0ull,
    270ull, 0ull, 270ull, 0ull,
    275ull, 0ull, 275ull, 0ull,
    275ull, 0ull,
};
// expectation corrected: kStopLimitMag_final 3006349506749355420ull -> 15015254700001776595ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kStopLimitMag_final 15015254700001776595ull -> 12421926773651986280ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kStopLimitMag_final 12421926773651986280ull -> 9254963348917194152ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kStopLimitMag_final 9254963348917194152ull -> 4769056648897025171ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (global exit children): kStopLimitMag_final 4769056648897025171ull -> 11244693855505198624ull, because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4); the trades did not move; harvested with PINEFORGE_P4_HARVEST against main 700c5d24 (every old pin reproduced) and this tree
// expectation corrected (WIN-CX exit-scratch re-pin): kStopLimitMag_final 11244693855505198624ull -> 14820437606442785893ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kStopLimitMag_final = 15148419567905537607ull;
constexpr Trade kStopLimitMag_trades[] = {
    {1736121660000LL, 1736121780000LL, 100.25, 101.5, 1, 0},
    {1736121660000LL, 1736121900000LL, 100.25, 102, 1, 0},
    {1736122080000LL, 1736122200000LL, 100.5, 101.25, 1, 0},
    {1736122260000LL, 1736122380000LL, 101.5, 101.75, 1, 0},
    {1736122260000LL, 1736122500000LL, 101.5, 100.5, 1, 0},
    {1736122680000LL, 1736122680000LL, 101, 101, 1, 0},
    {1736122680000LL, 1736122800000LL, 101, 102.5, 1, 0},
    {1736122980000LL, 1736123100000LL, 101, 100.75, 1, 0},
    {1736123160000LL, 1736123340000LL, 101, 101.5, 1, 0},
    {1736123160000LL, 1736123400000LL, 101, 101, 1, 0},
    // Derived from rule 13 (machine play): SO sells at bar 33's open; SL arms at 101.75 and buys two at bar 34's close.
    {1736123580000LL, 1736123640000LL, 100.5, 101.5, 1, 0},
    // Derived from rule 16 (machine play): one unit covers SO and the other opens a long that close_all sells at 102.
    {1736123640000LL, 1736123700000LL, 101.5, 102, 1, 0},
    {1736123880000LL, 1736123940000LL, 101.5, 100.75, 1, 1},
};

// expectation corrected (kQuiet_rows, 16 of 16 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   7724584198093564595ull -> 16959315319659428706ull
//   17550962243433917936ull -> 6593833943716572457ull
//   9541920816613443162ull -> 2703197803945279413ull
//   12710625101738735578ull -> 15190772270010299065ull
//   7320008065855094423ull -> 6464070309819418391ull
//   613337425736277998ull -> 2641424632348884334ull
//   3296452229754818486ull -> 11893536079922902070ull
//   6283008522085308740ull -> 2755832076334792388ull
//   11889563166378766795ull -> 11960057815978144331ull
//   17204044324582861992ull -> 10577829118282217256ull
//   8038452434220172750ull -> 4559471071286615118ull
//   5335291432203819963ull -> 13616694969642505019ull
//   238567153239955510ull -> 10908038571276323510ull
//   280037730591905536ull -> 4265099920160034432ull
//   8600631936408560883ull -> 11117851636219666803ull
//   6139548852501668824ull -> 15339934536417004376ull
// expectation corrected (v19-E, kQuiet_rows, 16 of 16 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   16959315319659428706ull -> 2251190330680026869ull
//   6593833943716572457ull -> 15910380323894423478ull
//   2703197803945279413ull -> 14880679048257127815ull
//   15190772270010299065ull -> 16864304942012172441ull
//   6464070309819418391ull -> 2793384994174118460ull
//   2641424632348884334ull -> 7368859546216696052ull
//   11893536079922902070ull -> 7236161865638212397ull
//   2755832076334792388ull -> 9180718770365304561ull
//   11960057815978144331ull -> 534753123503696323ull
//   10577829118282217256ull -> 257995351140209626ull
//   4559471071286615118ull -> 4505359601117927185ull
//   13616694969642505019ull -> 13588639401292320613ull
//   10908038571276323510ull -> 316557109720746540ull
//   4265099920160034432ull -> 117536285131979531ull
//   11117851636219666803ull -> 15011555328205275466ull
//   15339934536417004376ull -> 10880804929896122760ull
// expectation corrected (V19-FIX, kQuiet_rows, 16 of 16 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   2251190330680026869ull -> 428451890117060597ull
//   15910380323894423478ull -> 1939867743749048694ull
//   14880679048257127815ull -> 11195157439215676551ull
//   16864304942012172441ull -> 13964997473137927097ull
//   2793384994174118460ull -> 9212479816748968188ull
//   7368859546216696052ull -> 16000164592560197492ull
//   7236161865638212397ull -> 8130410293855426317ull
//   9180718770365304561ull -> 10300840897873716753ull
//   534753123503696323ull -> 16568174616242417603ull
//   257995351140209626ull -> 17876633525817055002ull
//   4505359601117927185ull -> 10659236710582653713ull
//   13588639401292320613ull -> 17983194377250571525ull
//   316557109720746540ull -> 2047181318263126988ull
//   117536285131979531ull -> 14672633943864425963ull
//   15011555328205275466ull -> 5161029633467225738ull
//   10880804929896122760ull -> 7726211904455540872ull
// expectation corrected (INT26 v19 hash re-pin, kQuiet_rows, 16 of 16 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   428451890117060597ull -> 16343339797501156050ull [H-THIN]
//   1939867743749048694ull -> 16937855132455432219ull [H-THIN]
//   11195157439215676551ull -> 4413074683041463858ull [H-THIN]
//   13964997473137927097ull -> 1254109408918791568ull [H-THIN]
//   9212479816748968188ull -> 13031573772438562141ull [H-THIN]
//   16000164592560197492ull -> 9886236508543006595ull [H-THIN]
//   8130410293855426317ull -> 7133223670036907210ull [H-THIN]
//   10300840897873716753ull -> 3481249560441549862ull [H-THIN]
//   16568174616242417603ull -> 4184701415579817428ull [H-THIN]
//   17876633525817055002ull -> 17420350975284167145ull [H-THIN]
//   10659236710582653713ull -> 14713852734592639794ull [H-THIN]
//   17983194377250571525ull -> 17934243807563394006ull [H-THIN]
//   2047181318263126988ull -> 4115550806570448239ull [H-THIN]
//   14672633943864425963ull -> 14750302925653734844ull [H-THIN]
//   5161029633467225738ull -> 15882033274424875345ull [H-THIN]
//   7726211904455540872ull -> 10123935771407189591ull [H-THIN]
// expectation corrected (WIN-CX exit-scratch re-pin, kQuiet_rows, 16 of 16 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   16343339797501156050ull -> 8149574256620571400ull
//   16937855132455432219ull -> 2534323577005950385ull
//   4413074683041463858ull -> 4031605357184282715ull
//   1254109408918791568ull -> 2861392792373039967ull
//   13031573772438562141ull -> 12167323230462253391ull
//   9886236508543006595ull -> 9207502280187663153ull
//   7133223670036907210ull -> 11086227247104507608ull
//   3481249560441549862ull -> 8976487380246679028ull
//   4184701415579817428ull -> 5168824950704996034ull
//   17420350975284167145ull -> 8900039261565060607ull
//   14713852734592639794ull -> 11547569178191958588ull
//   17934243807563394006ull -> 5387122891115555624ull
//   4115550806570448239ull -> 5751319911083259197ull
//   14750302925653734844ull -> 18268556929771542074ull
//   15882033274424875345ull -> 356431022670920623ull
//   10123935771407189591ull -> 4740848310305958617ull
constexpr std::uint64_t kQuiet_rows[] = {
    18404131384236995516ull, 1171535950786059426ull, 9210635803849705288ull, 9260572436940816451ull,
    8474596017215344173ull, 4223829985397728303ull, 12938279776828227122ull, 14820557794597222830ull,
    18375905524887743160ull, 3343024149770441765ull, 2381937803286694502ull, 16039748816311959350ull,
    8664794167717660895ull, 3279929220341587892ull, 17354963208171922973ull, 1690265549813523931ull,
};
constexpr std::uint64_t kQuiet_at_bar[] = {
    4ull, 0ull, 9ull, 0ull,
    17ull, 14ull, 22ull, 14ull,
    31ull, 27ull, 36ull, 27ull,
    41ull, 27ull, 46ull, 27ull,
    51ull, 27ull, 56ull, 27ull,
    61ull, 27ull, 66ull, 27ull,
    71ull, 27ull, 76ull, 27ull,
    81ull, 27ull, 86ull, 27ull,
};
constexpr std::uint64_t kQuiet_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    9ull, 0ull, 9ull, 0ull,
    17ull, 14ull, 17ull, 14ull,
    22ull, 14ull, 22ull, 14ull,
    31ull, 27ull, 31ull, 27ull,
    36ull, 27ull, 36ull, 27ull,
    41ull, 27ull, 41ull, 27ull,
    46ull, 27ull, 46ull, 27ull,
    51ull, 27ull, 51ull, 27ull,
    56ull, 27ull, 56ull, 27ull,
    61ull, 27ull, 61ull, 27ull,
    66ull, 27ull, 66ull, 27ull,
    71ull, 27ull, 71ull, 27ull,
    76ull, 27ull, 76ull, 27ull,
    81ull, 27ull, 81ull, 27ull,
    86ull, 27ull, 86ull, 27ull,
    86ull, 27ull,
};
// expectation corrected: kQuiet_final 6139548852501668824ull -> 15339934536417004376ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kQuiet_final 15339934536417004376ull -> 10880804929896122760ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kQuiet_final 10880804929896122760ull -> 7726211904455540872ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kQuiet_final 7726211904455540872ull -> 10123935771407189591ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kQuiet_final 10123935771407189591ull -> 4740848310305958617ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kQuiet_final = 1690265549813523931ull;
constexpr Trade kQuiet_trades[] = {
    {1736121720000LL, 1736121840000LL, 101.5, 102.25, 2, 0},
};

// expectation corrected (kQuietMag_rows, 16 of 16 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move:
//   5733365443022361725ull -> 1611239520478642856ull
//   10765881105436603986ull -> 15670924759075988135ull
//   10309005793693845566ull -> 8953422413855088901ull
//   4130036604897460242ull -> 8602069986686684101ull
//   282822265959139076ull -> 17678399590938719620ull
//   17106921954780902873ull -> 15811832608659800921ull
//   14287768468197425669ull -> 17460480541635931781ull
//   16598702599498466611ull -> 2259743306748045491ull
//   7476876757385613240ull -> 8947015072418775096ull
//   17399942887626154327ull -> 6496064291649989079ull
//   1540537395942304357ull -> 4703247870626149093ull
//   275319011854108248ull -> 17365430348831147992ull
//   10464635064168676601ull -> 7048118702907062137ull
//   16403636294463212927ull -> 14660228885507672831ull
//   8919487187323291724ull -> 17539868185903775948ull
//   12364294267467016655ull -> 15979450874488009551ull
// expectation corrected (v19-E, kQuietMag_rows, 16 of 16 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   1611239520478642856ull -> 1771071767131182639ull
//   15670924759075988135ull -> 11511402876228497534ull
//   8953422413855088901ull -> 13505881934138930069ull
//   8602069986686684101ull -> 17435988220685787619ull
//   17678399590938719620ull -> 3320320633831017015ull
//   15811832608659800921ull -> 14967137603421812042ull
//   17460480541635931781ull -> 8853087616657613471ull
//   2259743306748045491ull -> 18314669170025281607ull
//   8947015072418775096ull -> 10755318122153801645ull
//   6496064291649989079ull -> 10163627219265018624ull
//   4703247870626149093ull -> 114643937275360575ull
//   17365430348831147992ull -> 598916062260217647ull
//   7048118702907062137ull -> 13904582099442899970ull
//   14660228885507672831ull -> 10276732342521370229ull
//   17539868185903775948ull -> 7149263525418787648ull
//   15979450874488009551ull -> 18272199307858808366ull
// expectation corrected (V19-FIX, kQuietMag_rows, 16 of 16 values), because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree:
//   1771071767131182639ull -> 18395077400277767983ull
//   11511402876228497534ull -> 8974918290184464318ull
//   13505881934138930069ull -> 9820360325097478805ull
//   17435988220685787619ull -> 9357979130704319683ull
//   3320320633831017015ull -> 1380600006529331319ull
//   14967137603421812042ull -> 3158417560156675530ull
//   8853087616657613471ull -> 3834533453170743615ull
//   18314669170025281607ull -> 4903111063815600551ull
//   10755318122153801645ull -> 8341995541182971309ull
//   10163627219265018624ull -> 1420418759607814080ull
//   114643937275360575ull -> 6268521046740087103ull
//   598916062260217647ull -> 8200284679939302671ull
//   13904582099442899970ull -> 4063870167578037858ull
//   10276732342521370229ull -> 14848461357115496341ull
//   7149263525418787648ull -> 8190184809671648256ull
//   18272199307858808366ull -> 15117606282418226478ull
// expectation corrected (INT26 v19 hash re-pin, kQuietMag_rows, 16 of 16 values), because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move:
//   18395077400277767983ull -> 2680312739779497464ull [H-THIN]
//   8974918290184464318ull -> 14986120281306231523ull [H-THIN]
//   9820360325097478805ull -> 9036345257640757520ull [H-THIN]
//   9357979130704319683ull -> 2157695045143891892ull [H-THIN]
//   1380600006529331319ull -> 12933046682291176380ull [H-THIN]
//   3158417560156675530ull -> 1720445300800871165ull [H-THIN]
//   3834533453170743615ull -> 13872138906269598328ull [H-THIN]
//   4903111063815600551ull -> 7090820869966325000ull [H-THIN]
//   8341995541182971309ull -> 8891708591767162058ull [H-THIN]
//   1420418759607814080ull -> 16869781438282071171ull [H-THIN]
//   6268521046740087103ull -> 16039329020103217780ull [H-THIN]
//   8200284679939302671ull -> 646593827978091276ull [H-THIN]
//   4063870167578037858ull -> 33504042054535113ull [H-THIN]
//   14848461357115496341ull -> 18256975930975412058ull [H-THIN]
//   8190184809671648256ull -> 12491220415833066003ull [H-THIN]
//   15117606282418226478ull -> 6982614520627168209ull [H-THIN]
// expectation corrected (WIN-CX exit-scratch re-pin, kQuietMag_rows, 16 of 16 values), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt):
//   2680312739779497464ull -> 9333340017059272510ull
//   14986120281306231523ull -> 15987141302708526609ull
//   9036345257640757520ull -> 15079767904892030153ull
//   2157695045143891892ull -> 10009974374024641571ull
//   12933046682291176380ull -> 364918450021563834ull
//   1720445300800871165ull -> 13430013120434592295ull
//   13872138906269598328ull -> 4027773472432714106ull
//   7090820869966325000ull -> 2495614485233838938ull
//   8891708591767162058ull -> 2292950791775126868ull
//   16869781438282071171ull -> 5852828513081793629ull
//   16039329020103217780ull -> 5461389303617145026ull
//   646593827978091276ull -> 976811975934784762ull
//   33504042054535113ull -> 7960978910536098747ull
//   18256975930975412058ull -> 11498249311258653468ull
//   12491220415833066003ull -> 2323987420649558253ull
//   6982614520627168209ull -> 15720346930304559111ull
constexpr std::uint64_t kQuietMag_rows[] = {
    13854895877588515602ull, 14883191094588986002ull, 11783759680786197634ull, 7864700919151049631ull,
    3606301853352131672ull, 17319196374774054277ull, 825216863808170724ull, 3405971603540462532ull,
    11209807132188645754ull, 1279547320522254939ull, 8489983896154747660ull, 1850519970467637192ull,
    7654395768365651357ull, 1740807911486003374ull, 12357762424499390251ull, 4340212396786728665ull,
};
constexpr std::uint64_t kQuietMag_at_bar[] = {
    4ull, 0ull, 9ull, 0ull,
    17ull, 0ull, 22ull, 0ull,
    31ull, 0ull, 36ull, 0ull,
    41ull, 0ull, 46ull, 0ull,
    51ull, 0ull, 56ull, 0ull,
    61ull, 0ull, 66ull, 0ull,
    71ull, 0ull, 76ull, 0ull,
    81ull, 0ull, 86ull, 0ull,
};
constexpr std::uint64_t kQuietMag_folded[] = {
    4ull, 0ull, 4ull, 0ull,
    9ull, 0ull, 9ull, 0ull,
    17ull, 0ull, 17ull, 0ull,
    22ull, 0ull, 22ull, 0ull,
    31ull, 0ull, 31ull, 0ull,
    36ull, 0ull, 36ull, 0ull,
    41ull, 0ull, 41ull, 0ull,
    46ull, 0ull, 46ull, 0ull,
    51ull, 0ull, 51ull, 0ull,
    56ull, 0ull, 56ull, 0ull,
    61ull, 0ull, 61ull, 0ull,
    66ull, 0ull, 66ull, 0ull,
    71ull, 0ull, 71ull, 0ull,
    76ull, 0ull, 76ull, 0ull,
    81ull, 0ull, 81ull, 0ull,
    86ull, 0ull, 86ull, 0ull,
    86ull, 0ull,
};
// expectation corrected: kQuietMag_final 12364294267467016655ull -> 15979450874488009551ull, because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19); receipt cursors and trades did not move.
// expectation corrected (v19-E): kQuietMag_final 15979450874488009551ull -> 18272199307858808366ull, because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); the receipt bars, folded counts and trades did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows).
// expectation corrected (V19-FIX): kQuietMag_final 18272199307858808366ull -> 15117606282418226478ull, because R5 lane V19-FIX moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and K1 lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; the receipt bars, folded counts and trades did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the lane's tree.
// expectation corrected (INT26 v19 hash re-pin): kQuietMag_final 15117606282418226478ull -> 6982614520627168209ull [H-THIN], because the integrated tree's picks move v19 hash values inside the unreleased epoch: R5 lane H-THIN's hash step (the Pine host's excursion model leaves the source-layer fold, E19; a FIFO exit reserves its own entry's quantity, P10), R5 lane PAR-ORDERS-2's new transient coof_fill_forced_ fold and R5 lane PAR-MARGIN-2's post-fill margin waypoint and R5 lane PAR-CASHFEE's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since PAR-ORDERS' re-pin (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the receipt bars, folded counts and trades did not move.
// expectation corrected (WIN-CX exit-scratch re-pin): kQuietMag_final 6982614520627168209ull -> 15720346930304559111ull, because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (82ab96884e, LAB-QUIETFIX) move the broker-state hash; the trades, at_bar and folded values did not move; harvested with PINEFORGE_P4_HARVEST on 14da9f0d82 (.lane-out/receipts-harvest.txt).
constexpr std::uint64_t kQuietMag_final = 4340212396786728665ull;
constexpr Trade kQuietMag_trades[] = {
    {1736121720000LL, 1736121840000LL, 101.5, 102.25, 2, 0},
};

// P4_PINNED_DATA_END

bool operator==(const Trade& a, const Trade& b) {
    return a.entry_time == b.entry_time && a.exit_time == b.exit_time
        && a.entry_price == b.entry_price && a.exit_price == b.exit_price
        && a.qty == b.qty && a.open_at_end == b.open_at_end;
}

template <std::size_t N>
std::vector<std::uint64_t> list(const std::uint64_t (&values)[N]) {
    return {values, values + N};
}

template <std::size_t N>
std::vector<Trade> trades(const Trade (&values)[N]) {
    std::vector<Trade> out;
    for (const auto& t : values)
        if (t.open_at_end >= 0) out.push_back(t);
    return out;
}

struct Expected {
    Scenario scenario;
    bool magnifier;
    std::vector<std::uint64_t> rows;
    std::vector<std::uint64_t> at_bar;
    std::vector<std::uint64_t> folded;
    std::uint64_t final_hash;
    std::vector<Trade> trades;
};

#define P4_EXPECTED(name, scenario, magnifier)                                 \
    Expected{scenario, magnifier, list(k##name##_rows), list(k##name##_at_bar), \
             list(k##name##_folded), k##name##_final, trades(k##name##_trades)}

std::vector<Expected> expected() {
    return {
        P4_EXPECTED(Declined, Scenario::Declined, false),
        P4_EXPECTED(DeclinedMag, Scenario::Declined, true),
        P4_EXPECTED(Revive, Scenario::Revive, false),
        P4_EXPECTED(ReviveMag, Scenario::Revive, true),
        P4_EXPECTED(Cascade, Scenario::Cascade, false),
        P4_EXPECTED(CascadeMag, Scenario::Cascade, true),
        P4_EXPECTED(Brackets, Scenario::Brackets, false),
        P4_EXPECTED(BracketsMag, Scenario::Brackets, true),
        P4_EXPECTED(Groups, Scenario::Groups, false),
        P4_EXPECTED(GroupsMag, Scenario::Groups, true),
        P4_EXPECTED(StopLimit, Scenario::StopLimit, false),
        P4_EXPECTED(StopLimitMag, Scenario::StopLimit, true),
        P4_EXPECTED(Quiet, Scenario::Quiet, false),
        P4_EXPECTED(QuietMag, Scenario::Quiet, true),
    };
}

// On a failure the log shows each observed value beside its pin: every list
// entry that differs (index, observed, pinned), the final hash, and both
// trade lists in full when they differ.
void print_list(const char* field, const std::vector<std::uint64_t>& got,
                const std::vector<std::uint64_t>& want) {
    std::fprintf(stderr, "  %s: observed %zu values, pinned %zu\n", field, got.size(),
                 want.size());
    for (std::size_t i = 0; i < got.size() || i < want.size(); ++i) {
        if (i < got.size() && i < want.size() && got[i] == want[i]) continue;
        std::fprintf(stderr, "    %s[%zu] observed %lluull%s, pinned %lluull%s\n", field, i,
                     i < got.size() ? static_cast<unsigned long long>(got[i]) : 0ull,
                     i < got.size() ? "" : " (none)",
                     i < want.size() ? static_cast<unsigned long long>(want[i]) : 0ull,
                     i < want.size() ? "" : " (none)");
    }
}

void print_trades(const char* label, const std::vector<Trade>& values) {
    for (std::size_t i = 0; i < values.size(); ++i) {
        const Trade& t = values[i];
        std::fprintf(stderr, "    %s[%zu] {%lldLL, %lldLL, %.17g, %.17g, %.17g, %d}\n", label, i,
                     static_cast<long long>(t.entry_time), static_cast<long long>(t.exit_time),
                     t.entry_price, t.exit_price, t.qty, t.open_at_end);
    }
}

void check_pinned(const Expected& want) {
    const Observed got = observe(want.scenario, want.magnifier);
    const auto before = failures;
    CHECK(got.rows == want.rows);
    CHECK(got.at_bar == want.at_bar);
    CHECK(got.folded == want.folded);
    CHECK(got.final_hash == want.final_hash);
    CHECK(got.trades == want.trades);
    if (failures != before) {
        std::fprintf(stderr, "  scenario %s, magnifier %s\n", name_of(want.scenario),
                     want.magnifier ? "on" : "off");
        print_list("rows", got.rows, want.rows);
        print_list("at_bar", got.at_bar, want.at_bar);
        print_list("folded", got.folded, want.folded);
        std::fprintf(stderr, "  final_hash: observed %lluull, pinned %lluull\n",
                     static_cast<unsigned long long>(got.final_hash),
                     static_cast<unsigned long long>(want.final_hash));
        std::fprintf(stderr, "  trades: observed %zu, pinned %zu%s\n", got.trades.size(),
                     want.trades.size(), got.trades == want.trades ? ", equal" : "");
        if (!(got.trades == want.trades)) {
            print_trades("observed", got.trades);
            print_trades("pinned", want.trades);
        }
    }
}

// A read over driver points and account rows only allocates nothing. The
// run is over; the read is taken again from the last command, and it must
// end on the high water every row above that command reaches.
void a_commandless_read_allocates_nothing(bool magnifier) {
    WitnessHost host(Scenario::Quiet);
    // The read below walks the run's whole event record once it has ended.
    host.fixture_retain_all_events();
    run(host, Scenario::Quiet, magnifier);
    std::uint64_t last_command = 0;
    std::uint64_t high_water = 0;
    for (const auto& row : host.native_events(0)) {
        high_water = std::max(high_water, row.ordinal);
        if (row.command) last_command = row.ordinal;
    }
    CHECK(last_command > 0);
    CHECK(high_water > last_command);
    const auto& journal = NativeExecutionConsumer::bound(host);
    CHECK(journal.event_high_water() > last_command);
    const std::uint64_t terminal = host.terminal_cursor();
    // Start the read at the last command without writing either hash input.
    const auto terminal_high_water = journal.terminal_receipt_high_water();
    std::size_t allocations = global_allocation::allocations;
    const bool saw_command = journal.visit_commands_after(
        last_command, [](const native_order::CommandEvent&) { return true; });
    const auto end = journal.event_high_water();
    allocations = global_allocation::allocations - allocations;
    if (allocations != 0) {
        std::fprintf(stderr, "  commandless receipt read (magnifier %s): %zu allocations\n",
                     magnifier ? "on" : "off", allocations);
    }
    CHECK(allocations == 0);
    CHECK(!saw_command);
    CHECK(end == high_water);
    CHECK(journal.terminal_receipt_high_water() == terminal_high_water);
    CHECK(journal.event_high_water() == high_water);
    CHECK(host.terminal_cursor() == terminal);
}
#endif

}  // namespace

int main() {
#ifdef PINEFORGE_P4_HARVEST
    std::printf("// P4_PINNED_DATA_BEGIN\n");
    for (const Scenario scenario : kScenarios) {
        emit(scenario, false, observe(scenario, false));
        emit(scenario, true, observe(scenario, true));
    }
    std::printf("// P4_PINNED_DATA_END\n");
    return 0;
#else
    for (const auto& want : expected()) check_pinned(want);
    a_commandless_read_allocates_nothing(false);
    a_commandless_read_allocates_nothing(true);
    if (failures == 0) {
        std::printf("test_adapter_receipts_in_place: ok (%d checks)\n", checks);
        return 0;
    }
    std::fprintf(stderr, "test_adapter_receipts_in_place: %d of %d checks failed\n",
                 failures, checks);
    return 1;
#endif
}
