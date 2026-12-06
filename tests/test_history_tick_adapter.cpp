#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/detail/udt_graph.hpp>

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace pineforge;
using namespace pineforge::source;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { ++failures; \
    std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr); } } while (false)

PineStrategyConfig history_config() {
    PineStrategyConfig config{};
    config.calc_on_every_history_tick = true;
    config.varip_storage = PineVaripStorage::OutsideStore;
    config.src_series_active = true;
    return config;
}

const std::vector<Bar> chart{{100, 102, 96, 99, 10, 0},
                             {104, 106, 98, 103, 10, 60000},
                             {110, 112, 101, 108, 10, 120000}};
// The prices of `chart` on a 15-minute chart: one bar every 15 minutes from 00:00 UTC.
const std::vector<Bar> quarter_chart{{100, 102, 96, 99, 10, 0},
                                     {104, 106, 98, 103, 10, 900000},
                                     {110, 112, 101, 108, 10, 1800000}};

struct Client : PineStrategyHost {
    explicit Client(PineStrategyConfig config) {
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }
    int snapshots = 0, restores = 0, commits = 0;
    int ordinary = 10, saved = 0, persistent = 10;
    struct Read {
        int index, ordinary, persistent;
        double quote, prior, size, average;
        bool first, last, push;
    };
    std::vector<Read> reads;
    std::vector<native_order::ExecutionAppliedEvent> fills;
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override { fills.push_back(event); }
    auto pending() const { return adapter_.fixture_pending_snapshots(); }
    bool cap_active() const { return adapter_.cap.active(); }
    const auto& hashes() const { return broker_state_hashes_; }
    auto report_marks() const { return equity_curve_.size(); }
    double ledger(const char* id) const { return adapter_.fixture_close_logical_units(id); }
    void freeze_view() { freeze_script_position_view(); }
    double visible_size() const { return signed_position_size(); }
    std::function<void(Client&, int)> place;
    void snapshot_script_state() override { ++snapshots; saved = ordinary; }
    void restore_script_state() override { ++restores; ordinary = saved; }
    void commit_script_state() override { ++commits; }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({pine_bar_index(), ++ordinary, ++persistent, bar.close,
                         source_series("close")[1], signed_position_size(), position_entry_price_,
                         is_first_tick(), is_last_tick(), history_advances_new_bar()});
        if (place) place(*this, static_cast<int>(reads.size()));
    }
    void walk(const std::vector<Bar>& bars, const char* input = "1",
              const char* script = "1", bool magnify = false) {
        run(bars.data(), static_cast<int>(bars.size()), input, script, magnify);
    }
};

// `quarter_chart` walked on its own bars: input and script "15", a 24x7 UTC calendar, no magnifier.
void walk_quarter_chart(Client& client) {
    client.set_syminfo_session("24x7");
    client.set_syminfo_timezone("UTC");
    client.walk(quarter_chart, "15", "15");
}

void chart_transaction_and_terminal_market() {
    for (bool pooc : {false, true}) {
        auto config = history_config();
        config.process_orders_on_close = pooc;
        config.calc_on_order_fills = true;
        Client client(config);
        client.set_broker_state_hash_recording(true);
        client.place = [](Client& host, int execution) {
            if (execution == 4) host.strategy_entry("terminal", true);
        };
        client.walk(chart);
        CHECK(client.last_error().empty());
        CHECK(client.snapshots == 3 && client.restores == 12 && client.commits == 3);
        CHECK(client.hashes().size() == 3 && client.report_marks() == 3);
        CHECK(client.reads.size() == 12);
        if (client.reads.size() != 12) continue;
        for (int i = 0; i < 12; ++i) {
            const auto& r = client.reads[i];
            const auto& b = chart[i / 4];
            const double points[]{b.open, b.high, b.low, b.close};
            CHECK(r.index == i / 4 && r.quote == points[i % 4]);
            CHECK(r.ordinary == 11 + i / 4 && r.persistent == 11 + i);
            CHECK(r.first == (i % 4 == 0) && r.last == (i % 4 == 3) && r.push);
            CHECK(i < 4 ? std::isnan(r.prior) : r.prior == chart[i / 4 - 1].close);
            CHECK(r.size == (i < 4 ? 0 : 1));
            if (i >= 4) CHECK(r.average == 104);
        }
    }
}

void omitted_and_disabled() {
    PineStrategyConfig omitted{};
    auto disabled = omitted;
    disabled.varip_storage = PineVaripStorage::StoreBacked;
    disabled.calc_on_every_history_tick = false;
    Client inherited(omitted), stated(disabled);
    for (auto* client : {&inherited, &stated}) {
        client->set_broker_state_hash_recording(true);
        client->place = [](Client& h, int bar) {
            if (bar == 1) h.strategy_entry("entry", true);
            if (bar == 2) h.strategy_close("entry");
        };
        client->walk(chart);
        CHECK(client->last_error().empty() && client->reads.size() == chart.size());
        CHECK(client->history_tick_coverage().empty() && client->trade_count() == 1);
    }
    CHECK(inherited.hashes().size() == chart.size() && inherited.hashes() == stated.hashes());
    CHECK(inherited.broker_state_hash() == stated.broker_state_hash());
    if (inherited.trade_count() == 1 && stated.trade_count() == 1) {
        const auto a = inherited.get_trade(0), b = stated.get_trade(0);
        CHECK(a.entry_price == b.entry_price && a.exit_price == b.exit_price && a.qty == b.qty);
    }
}

void store_admission_before_checkpoint() {
    namespace pd = pineforge::detail;
    std::vector<std::byte> memory(4096 * 128);
    pd::FixedMemoryScratchBacking backing({memory.data(), memory.size()}, 4096);
    auto store = pd::o1::Store::open({}, backing);
    pd::o1::UdtGraph graph(*store);
    auto root = graph.root(graph.make(sizeof(int)));
    for (auto storage : {PineVaripStorage::StoreBacked, PineVaripStorage::Unknown}) {
        auto config = history_config();
        config.varip_storage = storage;
        Client client(config);
        client.place = [&](Client&, int) {
            const auto object = graph.edge(root, 0);
            graph.set_scalar(object, graph.scalar<int>(object) + 1);
        };
        client.walk(chart);
        CHECK(run_failure_value_of(client).code == RunFailureCode::run_mode_unsupported);
        CHECK(client.reads.empty() && client.snapshots == 0);
        CHECK(graph.scalar<int>(graph.edge(root, 0)) == 0);
        CHECK(client.last_error().find("calc_on_every_history_tick does not support "
                                       "varip objects in the Store") != std::string::npos);
    }
    Client scalar(history_config());
    scalar.walk(chart);
    CHECK(scalar.last_error().empty() && scalar.persistent == 22);
}

void projected_timing() {
    NativeBeginArgs args{};
    args.bars = chart.data(); args.n = static_cast<int>(chart.size());
    args.input_tf = args.script_tf = "1";
    for (bool history : {false, true}) {
        PineExecutionAdapter adapter;
        auto config = history_config();
        config.calc_on_every_history_tick = history;
        config.process_orders_on_close = config.calc_on_order_fills = true;
        const auto spec = adapter.project(config, {}, args);
        CHECK(spec.exact_waypoint_execution == history && spec.intrabar.is_none());
        CHECK(spec.calculation == (history ? NativeCalculationTrigger::EveryModeledPoint
                                           : NativeCalculationTrigger::BarCloseAndFills));
        CHECK(spec.max_recalculations_per_point == (history ? 0 : kCoofLoopGuard));
        CHECK(spec.close_execution == (history ? NativeCloseExecution::NextEligiblePoint
                                               : NativeCloseExecution::AfterCalculation));
    }
    PineStrategyConfig omitted{};
    CHECK(!omitted.calc_on_every_history_tick);
    PineExecutionAdapter adapter;
    args.is_stream = true;
    try {
        (void)adapter.project(history_config(), {}, args);
        CHECK(false);
    } catch (const std::exception& e) {
        CHECK(std::string(e.what()) == "close-only stream cannot honour compiled declaration: "
                                       "calc_on_every_history_tick");
    }
    args.is_stream = false;
    StrategyOverrides overrides{};
    overrides.pyramiding = 2;
    for (int option = 0; option < 3; ++option) {
        args.overrides_opaque = option == 0 ? &overrides : nullptr;
        args.warmup_n = option == 1 ? 1 : 0;
        StagedConfiguration staged{};
        if (option == 2) {
            staged.account_fx_effective_from_ms = {0};
            staged.account_fx_per_quote = {2};
        }
        try {
            (void)adapter.project(history_config(), staged, args);
            CHECK(false);
        } catch (const std::exception& e) {
            CHECK(classify_run_failure(e).code == RunFailureCode::run_mode_unsupported);
        }
    }
}

void magnifier_ownership() {
    std::vector<Bar> minutes;
    for (int i = 0; i < 60; ++i) {
        const double o = 100 + 2 * i;
        minutes.push_back({o, o + 1, o - 1, o, 1, i * 60000});
    }
    Client client(history_config());
    NativeBeginArgs args{};
    args.bars = minutes.data(); args.n = static_cast<int>(minutes.size());
    args.input_tf = "1"; args.script_tf = "15"; args.bar_magnifier = true;
    PineExecutionAdapter projector;
    const auto value = projector.project(history_config(), {}, args);
    const auto* lower = value.intrabar.lower();
    CHECK(lower && lower->bars.size() == 34);
    if (lower && lower->bars.size() == 34) {
        for (int phase : {0, 1}) {
            const auto& straddler = lower->bars[phase * 17 + 9];
            CHECK(straddler.timestamp == minutes[phase * 30 + 15].timestamp + 1);
            CHECK(straddler.open == minutes[phase * 30 + 14].open);
            CHECK(straddler.close == minutes[phase * 30 + 15].close);
        }
    }
    client.walk(minutes, "1", "15", true);
    CHECK(client.last_error().empty());
    CHECK(client.reads.size() == 124);
    const auto& coverage = client.history_tick_coverage();
    CHECK(coverage.size() == 4);
    if (client.reads.size() != 124 || coverage.size() != 4) return;
    int execution = 0;
    for (int b = 0; b < 4; ++b) {
        const int at = b * 15;
        const bool later = b % 2 != 0;
        std::vector<double> want;
        if (later) want.push_back(minutes[at].open);
        for (int k = at - int(later); k < at + 14; k += 2) {
            want.insert(want.end(), {minutes[k].open, minutes[k].low,
                                     minutes[k + 1].high, minutes[k + 1].close});
        }
        if (!later) want.push_back(minutes[at + 14].close);
        CHECK(coverage[b].actual_points == (later ? 33 : 29));
        CHECK(coverage[b].actual_slots == (later ? 8 : 7));
        for (double quote : want) {
            CHECK(client.reads[execution].index == b);
            CHECK(client.reads[execution++].quote == quote);
        }
    }
}

void incomplete_or_unmeasured_window() {
    for (int which : {0, 1, 2, 3}) {
        const bool late = which == 1, other = which == 2, no_print = which == 3;
        std::vector<Bar> feed;
        const int step = other || which == 0 ? 60000 : 10000;
        for (int t = late ? 10000 : 0; t < (other ? 17 : 1) * 60000; t += step)
            feed.push_back({10, 10, 10, 10, no_print && t == 0 ? 0.0 : 1.0, t});
        Client client(history_config());
        client.walk(feed, step == 60000 ? "1" : "10S", other ? "17" : "1", true);
        CHECK(run_failure_value_of(client).code == RunFailureCode::run_options_rejected);
        CHECK(!client.last_error().empty() && client.reads.empty() && client.snapshots == 0);
        const auto& coverage = client.history_tick_coverage();
        CHECK(coverage.size() == 1);
        if (coverage.size() != 1) continue;
        const auto& row = coverage.front();
        CHECK(!row.bodies.has_value());
        if (other) {
            CHECK(row.reason == "history magnifier sub-bars do not tile the chart bar; "
                                "adjacent-bar TradingView ownership is unverified");
            CHECK(client.last_error().find(row.reason) != std::string::npos);
        } else if (no_print) {
            CHECK(!row.reason.empty() && row.actual_points < row.required_points);
        } else {
            CHECK(row.required_input_clock == "10s" && row.actual_input_clock == (late ? "10s" : "1m"));
            CHECK(row.required_slots == 6 && row.actual_slots == (late ? 5 : 0));
            CHECK(row.required_points == 24 && row.actual_points == (late ? 20 : 4));
            CHECK(row.path_kind == (late ? "partial lower" : "chart OHLC only"));
            CHECK(row.missing_from_ms == 0 && row.missing_to_ms == (late ? 10000 : 60000));
        }
    }
}

enum class Close { EmptyId, FullPercent, PartialWithCap, ReissuedExit, Immediately };
// Measured on TradingView with owned scripts (2026-12-01, UTC) on a 15-minute
// 24x7 UTC chart (BTCUSDT): a market order a history-tick execution placed
// before the bar's close fills at that execution's point.
void close_timing(Close form) {
    auto config = history_config();
    config.process_orders_on_close = true;
    config.pyramiding = 0;
    Client client(config);
    const double absent = na<double>();
    const bool short_side = form == Close::ReissuedExit;
    const bool immediate = form == Close::Immediately;
    client.place = [&](Client& h, int execution) {
        if (execution == 1) {
            if (form == Close::PartialWithCap) h.set_pine_risk_max_intraday_filled_orders(10);
            h.strategy_entry("seed", !short_side, absent, absent, 4);
        }
        if (short_side && execution == 4) h.strategy_exit("protect", "seed", absent, 120);
        if (execution != 6) return;
        const auto before = h.fills.size();
        CHECK(before == 1 && h.reads.back().size == (short_side ? -4 : 4));
        switch (form) {
        case Close::EmptyId: h.strategy_close(""); break;
        case Close::FullPercent: h.strategy_close("seed", "", absent, 100); break;
        case Close::PartialWithCap:
            CHECK(h.cap_active());
            h.strategy_close("seed", "", 1);
            break;
        case Close::ReissuedExit: {
            bool predecessor = false;
            for (const auto& p : h.pending())
                if (!p.staged && p.snapshot.source_id == "protect"
                    && p.snapshot.family == PineOrderFamily::ExitStop) predecessor = true;
            CHECK(predecessor);
            h.strategy_exit("protect", "seed", absent, 105);
            break;
        }
        case Close::Immediately: h.strategy_close("", "", absent, absent, true); break;
        }
        if (!immediate) CHECK(h.fills.size() == before && h.visible_size() == (short_side ? -4 : 4));
        CHECK(h.physical_position().signed_units == (immediate ? 0 : short_side ? -4 : 4));
        if (!immediate) h.freeze_view();
    };
    walk_quarter_chart(client);
    CHECK(client.last_error().empty());
    CHECK(client.fills.size() == 2 && client.reads.size() == 12);
    if (client.fills.size() != 2 || client.reads.size() != 12) return;
    const auto& fill = client.fills[1];
    CHECK(fill.closed_units == (form == Close::PartialWithCap ? 1 : 4));
    // expectation corrected (#1356): 98 -> 106 for the empty-id, full-percent and partial closes, because
    // execution 6's close now fills at that execution's point. The reissued stop exit and the immediate close
    // keep 106: engine records with no TradingView side.
    CHECK(fill.resolved_price == 106);
    CHECK(fill.cursor.point.path_phase == (immediate ? NativePathPhase::High : NativePathPhase::Low));
    CHECK(client.reads[6].size == (form == Close::PartialWithCap ? 3 : 0));
    // expectation corrected (#1356): 102 -> 100, because execution 1's entry now fills at that execution's point.
    CHECK(client.reads[6].average == (form == Close::PartialWithCap ? 100 : 0));
}

// Measured on TradingView with owned scripts (2026-12-01, UTC) on a 15-minute
// 24x7 UTC chart (BTCUSDT): a market order a history-tick execution placed
// before the bar's close fills at that execution's point.
void fifo_site_across_executions(bool waiting) {
    auto config = history_config();
    config.pyramiding = 6;
    config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    config.default_qty_value = 100;
    Client client(config);
    const double absent = na<double>();
    const auto live_close = [](const Client& h, const char* id) {
        for (const auto& p : h.pending())
            if (!p.staged && p.snapshot.family == PineOrderFamily::Close && p.snapshot.source_id == id)
                return p;
        return PineExecutionAdapter::FixturePendingSnapshot{};
    };
    std::uint64_t first = 0;
    client.place = [&](Client& h, int execution) {
        if (execution <= 3) {
            const char* ids[]{"old", "A", "B"};
            h.strategy_entry(ids[execution - 1], true, absent, absent, execution + 1);
        }
        if (execution == 5) {
            if (waiting) h.strategy_entry("A", true, 50, absent, 1);
            h.strategy_close("A", "", absent, absent, false, 7);
            first = live_close(h, "A").incarnation;
            CHECK(first != 0);
        }
        if (execution == 7) {
            CHECK((live_close(h, "A").incarnation == first) == waiting);
            if (waiting) {
                const auto orders = h.native_working_requests();
                bool parent_and_child = false;
                for (const auto& order : orders) {
                    if (order.definition->handle.incarnation != first) continue;
                    const auto* owner = std::get_if<native_order::WaitForApplied>(
                        &order.definition->request.owner);
                    if (!owner) continue;
                    for (const auto& parent : orders)
                        if (parent.definition->handle == owner->parent
                            && parent.definition->request.label == "A"
                            && std::holds_alternative<native_order::Limit>(parent.definition->request.trigger))
                            parent_and_child = true;
                }
                CHECK(parent_and_child);
            }
            CHECK(h.ledger("A") == (waiting ? 3 : 0));
            h.strategy_close("B", "", absent, absent, false, 7);
            const auto replacement = live_close(h, "B");
            CHECK(replacement.incarnation != 0);
            CHECK(replacement.snapshot.close_first_id.empty() || replacement.snapshot.close_first_id == "B");
            CHECK(live_close(h, "A").incarnation == 0);
        }
        if (execution == 8) {
            CHECK(h.ledger("B") == 0 && h.ledger("old") == 2);
            CHECK(h.ledger("A") == (waiting ? 3 : 0));
            CHECK(h.reads.back().size == (waiting ? 5 : 2));
            h.strategy_close("old", "", absent, absent, false, 7);
        }
    };
    walk_quarter_chart(client);
    CHECK(client.last_error().empty());
    CHECK(client.fills.size() == (waiting ? 5U : 6U));
    if (client.fills.size() != (waiting ? 5U : 6U)) return;
    // expectation corrected (#1356): 106 -> 104, because execution 5's close now fills at that execution's point.
    if (!waiting) CHECK(client.fills[3].resolved_price == 104 && client.fills[3].closed_units == 3);
    const auto& b = client.fills[waiting ? 3 : 4];
    // expectation corrected (#1356): 103 -> 98, because execution 7's close now fills at that execution's point.
    CHECK(b.resolved_price == 98 && b.closed_units == 4);
    CHECK(client.fills.back().closed_units == 2);
    CHECK(client.get_trade(0).entry_id == "old" && client.get_trade(0).qty == 2);
}

void fifo_site_within_execution() {
    auto config = history_config();
    config.pyramiding = 3;
    Client client(config);
    const double absent = na<double>();
    bool linked = false;
    client.place = [&](Client& h, int execution) {
        if (execution == 1 || execution == 2)
            h.strategy_entry(execution == 1 ? "A" : "B", true, absent, absent, 2);
        if (execution != 5) return;
        h.strategy_close("A", "", absent, absent, false, 7);
        h.strategy_close("B", "", absent, absent, false, 7);
        for (const auto& p : h.pending())
            if (!p.staged && p.snapshot.family == PineOrderFamily::Close && p.snapshot.source_id == "B")
                linked = p.snapshot.close_first_id == "A";
    };
    client.walk(chart);
    CHECK(client.last_error().empty() && linked);
}

// The prices of `chart`, one bar at each open of `opens`.
std::vector<Bar> chart_at(const std::vector<std::int64_t>& opens) {
    std::vector<Bar> bars;
    for (std::size_t k = 0; k < opens.size() && k < chart.size(); ++k) {
        bars.push_back(chart[k]);
        bars.back().timestamp = opens[k];
    }
    return bars;
}

// A daily, weekly or monthly chart walked on its own bars, without the
// magnifier: each bar is one interval of the session calendar and runs the
// script four times, at its open, high, low and close, as on a minute chart.
// Measured on TradingView with owned scripts (2026-12-05, UTC): an owned
// synthetic history-tick script, long and short mirror, ran at each bar's
// open, high, low and close on 1D charts of crypto 24/7 (BTCUSDT, ETHUSDT.P)
// and CME futures (ES1!), and on 1W and 1M charts of crypto 24/7 (BTCUSDT)
// and CME futures (ES1!).
void calendar_chart_executions(const char* session, const char* zone, const char* tf,
                               const std::vector<std::int64_t>& opens) {
    const auto bars = chart_at(opens);
    const std::size_t n = bars.size();
    Client client(history_config());
    client.set_syminfo_session(session);
    client.set_syminfo_timezone(zone);
    client.walk(bars, tf, tf, false);
    CHECK(client.last_error().empty());
    const auto& coverage = client.history_tick_coverage();
    CHECK(n == 3 && client.reads.size() == 4 * n && coverage.size() == n);
    if (n != 3 || client.reads.size() != 4 * n || coverage.size() != n) return;
    for (std::size_t i = 0; i < 4 * n; ++i) {
        const auto& r = client.reads[i];
        const auto& b = bars[i / 4];
        const double points[]{b.open, b.high, b.low, b.close};
        const int bar = static_cast<int>(i / 4), execution = static_cast<int>(i);
        CHECK(r.index == bar && r.quote == points[i % 4]);
        // `ordinary` is a var counter, rolled back before each run (one step
        // per bar), and `persistent` a varip counter, kept across runs (one
        // step per run): both are instances of the history-tick class.
        CHECK(r.ordinary == 11 + bar && r.persistent == 11 + execution);
        CHECK(r.first == (i % 4 == 0) && r.last == (i % 4 == 3) && r.push);
        CHECK(i < 4 ? std::isnan(r.prior) : r.prior == bars[i / 4 - 1].close);
    }
    // The coverage records: engine records with no TradingView side.
    for (std::size_t k = 0; k < n; ++k) {
        const auto& row = coverage[k];
        CHECK(row.reason.empty() && row.path_kind == "chart OHLC only");
        CHECK(row.required_points == 4 && row.actual_points == 4 && row.bodies == 4);
        CHECK(row.required_input_clock == tf && row.actual_input_clock == tf);
        CHECK(row.chart_open_ms == bars[k].timestamp && row.chart_end_ms);
        if (!row.chart_end_ms) continue;
        // The input reaches the interval's last traded close, not a fixed length.
        CHECK(row.available_to_ms == row.chart_end_ms && *row.chart_end_ms > bars[k].timestamp);
        if (k + 1 < n) CHECK(*row.chart_end_ms <= bars[k + 1].timestamp);
    }
}

constexpr std::int64_t kHourMs = 3600000, kDayMs = 24 * kHourMs;
// The CME session that closes on 7 Jan 2025 opens on 6 Jan at 17:00 CST, 23:00 UTC.
constexpr std::int64_t kCmeOpen = 1736204400000LL;
// 6 Jan 2025 00:00 UTC, a Monday.
constexpr std::int64_t kUtcOpen = 1736121600000LL;

void daily_chart() {
    calendar_chart_executions("1700-1600", "America/Chicago", "1D",
                              {kCmeOpen, kCmeOpen + kDayMs, kCmeOpen + 2 * kDayMs});
    calendar_chart_executions("24x7", "UTC", "1D",
                              {kUtcOpen, kUtcOpen + kDayMs, kUtcOpen + 2 * kDayMs});
}

void weekly_monthly_chart() {
    // A week opens with the session of its Monday: on Sunday at 17:00 CST, or
    // on Monday at 00:00 UTC.
    constexpr std::int64_t week = 7 * kDayMs, cme_week = kCmeOpen - kDayMs;
    calendar_chart_executions("1700-1600", "America/Chicago", "1W",
                              {cme_week, cme_week + week, cme_week + 2 * week});
    calendar_chart_executions("24x7", "UTC", "1W",
                              {kUtcOpen, kUtcOpen + week, kUtcOpen + 2 * week});
    // A month opens with the session of its first date: 1 Jan, 1 Feb and
    // 1 Mar 2025 at 00:00 UTC, or at 17:00 CST the evening before.
    const std::vector<std::int64_t> months{1735689600000LL, 1738368000000LL, 1740787200000LL};
    calendar_chart_executions("24x7", "UTC", "1M", months);
    calendar_chart_executions("1700-1600", "America/Chicago", "1M",
                              {months[0] - kHourMs, months[1] - kHourMs, months[2] - kHourMs});
}

// Without a fixed length each input bar must still be exactly one chart
// interval: a bar that does not open its session day, or two bars inside one
// day, refuse the run before it executes. This row has no TradingView side:
// it checks the engine's own refusal of such input and the coverage record
// that names it.
void daily_chart_misaligned() {
    struct Feed {
        const char* session;
        const char* zone;
        std::vector<std::int64_t> opens;
    };
    const Feed feeds[]{
        {"1700-1600", "America/Chicago",
         {kCmeOpen + kHourMs, kCmeOpen + kDayMs + kHourMs, kCmeOpen + 2 * kDayMs + kHourMs}},
        {"24x7", "UTC", {kUtcOpen, kUtcOpen + 12 * kHourMs, kUtcOpen + kDayMs}}};
    for (const auto& feed : feeds) {
        const auto bars = chart_at(feed.opens);
        Client client(history_config());
        client.set_syminfo_session(feed.session);
        client.set_syminfo_timezone(feed.zone);
        client.walk(bars, "1D", "1D", false);
        CHECK(run_failure_value_of(client).code == RunFailureCode::run_options_rejected);
        CHECK(client.reads.empty() && client.snapshots == 0);
        CHECK(client.last_error().find("misaligned chart input") != std::string::npos);
        // The coverage record of the refusal: an engine record with no
        // TradingView side.
        const auto& coverage = client.history_tick_coverage();
        CHECK(!coverage.empty() && coverage.front().reason == "misaligned chart input");
    }
}

// Market entries placed by executions 1 to 4 (bar 0's open, high, low and
// close; the bars walk high first), then a close_all placed by execution 5
// (bar 1's open): the five fill prices, in order.
void market_fill_points(const char* session, const char* zone, const char* tf,
                        const std::vector<std::int64_t>& opens, const std::vector<double>& want) {
    auto config = history_config();
    config.pyramiding = 4;
    config.slippage = 0;
    Client client(config);
    client.set_syminfo_session(session);
    client.set_syminfo_timezone(zone);
    client.place = [](Client& h, int execution) {
        const char* ids[]{"open", "high", "low", "close"};
        if (execution <= 4) h.strategy_entry(ids[execution - 1], true);
        if (execution == 5) h.strategy_close_all();
    };
    const auto bars = chart_at(opens);
    client.walk(bars, tf, tf, false);
    CHECK(client.last_error().empty() && client.fills.size() == want.size());
    for (std::size_t i = 0; i < client.fills.size() && i < want.size(); ++i)
        CHECK(client.fills[i].resolved_price == want[i]);
}

// On an intraday, daily, weekly or monthly chart walked on its own bars,
// TradingView fills a market order at the point of the execution that placed
// it; one from the close execution fills at the next bar's open. Measured on
// TradingView with owned scripts (2026-12-05, UTC): an owned synthetic
// history-tick script (calc_on_every_history_tick = true, market entries on a
// bar's emulated ticks, then close_all), long and short mirror. Read on these
// charts, every cycle at the placement point:
// - 1D on a 24x7 UTC calendar: crypto 24/7 (BTCUSDT, ETHUSDT.P);
// - 1D on the 1700-1600 America/Chicago calendar: CME futures (ES1!);
// - 1W and 1M: crypto 24/7 (BTCUSDT), asserted below on a 24x7 UTC
//   calendar, and CME futures (ES1!);
// - 15 (intraday) on a 24x7 UTC calendar and on exchange calendars: crypto
//   24/7 (BTCUSDT), CME futures (ES1!, NQ1!), a US stock (AAPL), an India
//   index (NIFTY), FX (EURUSD) and metal (XAUUSD), measured 2026-12-01 (UTC).
const std::vector<double> kAtPlacementPoint{100, 102, 96, 104, 104};

void daily_market_fill_point() {
    market_fill_points("24x7", "UTC", "1D", {kUtcOpen, kUtcOpen + kDayMs, kUtcOpen + 2 * kDayMs},
                       kAtPlacementPoint);
    market_fill_points("1700-1600", "America/Chicago", "1D",
                       {kCmeOpen, kCmeOpen + kDayMs, kCmeOpen + 2 * kDayMs}, kAtPlacementPoint);
}

void weekly_market_fill_point() {
    constexpr std::int64_t week = 7 * kDayMs;
    market_fill_points("24x7", "UTC", "1W", {kUtcOpen, kUtcOpen + week, kUtcOpen + 2 * week},
                       kAtPlacementPoint);
}

void monthly_market_fill_point() {
    // 1 Jan, 1 Feb and 1 Mar 2025 at 00:00 UTC.
    market_fill_points("24x7", "UTC", "1M", {1735689600000LL, 1738368000000LL, 1740787200000LL},
                       kAtPlacementPoint);
}

void intraday_market_fill_point() {
    // 00:00, 00:15 and 00:30 on 1 Jan 1970 UTC.
    market_fill_points("24x7", "UTC", "15", {0, 900000, 1800000}, kAtPlacementPoint);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string row = argv[1];
    if (row == "projection") projected_timing();
    else if (row == "omitted_and_disabled") omitted_and_disabled();
    else if (row == "chart_transaction") chart_transaction_and_terminal_market();
    else if (row == "store_admission") store_admission_before_checkpoint();
    else if (row == "quarter_ownership") magnifier_ownership();
    else if (row == "input_admission") incomplete_or_unmeasured_window();
    else if (row == "empty_id_close") close_timing(Close::EmptyId);
    else if (row == "full_percent_close") close_timing(Close::FullPercent);
    else if (row == "cap_partial_close") close_timing(Close::PartialWithCap);
    else if (row == "reissued_exit") close_timing(Close::ReissuedExit);
    else if (row == "immediate_close") close_timing(Close::Immediately);
    else if (row == "two_closes") fifo_site_across_executions(false);
    else if (row == "live_site") fifo_site_across_executions(true);
    else if (row == "same_execution_site") fifo_site_within_execution();
    else if (row == "daily_chart") daily_chart();
    else if (row == "weekly_monthly_chart") weekly_monthly_chart();
    else if (row == "daily_chart_misaligned") daily_chart_misaligned();
    else if (row == "daily_market_fill_point") daily_market_fill_point();
    else if (row == "weekly_market_fill_point") weekly_market_fill_point();
    else if (row == "monthly_market_fill_point") monthly_market_fill_point();
    else if (row == "intraday_market_fill_point") intraday_market_fill_point();
    else return 2;
    return failures != 0;
}
