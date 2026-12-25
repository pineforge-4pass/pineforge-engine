#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/detail/udt_graph.hpp>
#include <pineforge/selected_window.h>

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
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_string("currency", "USD");
    }
    int snapshots = 0, commits = 0;
    int ordinary = 10, saved = 0, persistent = 10;
    struct Read {
        int index, ordinary, persistent;
        double quote, prior, size, average;
        int open_trades;
        double entry_price;
        int entry_bar;
        bool first, last, push, fill_recalculation;
        double lot_profit, gross;
    };
    std::vector<Read> reads;
    std::vector<native_order::ExecutionAppliedEvent> fills;
    std::vector<std::size_t> calculations_at_fill;
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back(event);
        calculations_at_fill.push_back(reads.size());
    }
    bool cap_active() const { return adapter_.capture_replay_risk_config().max_intraday_filled_orders > 0; }
    const auto& hashes() const { return broker_state_hashes_; }
    auto report_marks() const { return equity_curve_.size(); }
    double visible_size() const { return signed_position_size(); }
    std::function<void(Client&, int)> place;
    void snapshot_script_state() override { ++snapshots; saved = ordinary; }
    void restore_script_state() override { ordinary = saved; }
    void commit_script_state() override { ++commits; }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({pine_bar_index(), ++ordinary, ++persistent, bar.close,
                         source_series("close")[1], signed_position_size(), position_entry_price_,
                         position_entry_count_, open_trade_entry_price(0), open_trade_entry_bar_index(0),
                         is_first_tick(), is_last_tick(), history_advances_new_bar(),
                         adapter_.fixture_coof_recalc_active(), open_trade_profit(0),
                         open_profit(bar.close)});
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
    const auto check = [](bool on_close, double entry_price, int entry_bar) {
        auto config = history_config();
        config.process_orders_on_close = on_close;
        config.calc_on_order_fills = true;
        Client client(config);
        client.set_broker_state_hash_recording(true);
        client.place = [](Client& host, int execution) {
            if (execution == 4) host.strategy_entry("terminal", true);
        };
        client.walk(chart);
        CHECK(client.last_error().empty());
        CHECK(client.snapshots == 3 && client.commits == 3);
        CHECK(client.hashes().size() == 3 && client.report_marks() == 3);
        CHECK(client.reads.size() == 12);
        // The driver counts the three before each close at its own points, and nobody counts them twice.
        CHECK(client.native_recalculation_count() == 9);
        if (client.reads.size() != 12) return;
        for (int i = 0; i < 12; ++i) {
            const auto& r = client.reads[i];
            const auto& b = chart[i / 4];
            const double points[]{b.open, b.high, b.low, b.close};
            CHECK(r.index == i / 4 && r.quote == points[i % 4]);
            CHECK(r.ordinary == 11 + i / 4 && r.persistent == 11 + i);
            // Version 5 rules 23 and 24: barstate.isnew and isconfirmed are true on every history run.
            CHECK(r.first && r.last && r.push);
            CHECK(i < 4 ? std::isnan(r.prior) : r.prior == chart[i / 4 - 1].close);
            CHECK(r.size == (i < 4 ? 0 : 1));
            if (i >= 4) {
                CHECK(r.average == entry_price);
                CHECK(r.open_trades == 1);
                CHECK(r.entry_price == entry_price);
                CHECK(r.entry_bar == entry_bar);
            }
        }
    };
    check(false, chart[1].open, 1);
    // expectation corrected: 104 -> 99, because rule 3 fills the entry at the submitting close.
    check(true, chart[0].close, 0);
}

const Bar high_second_bar{100, 106, 90, 102, 10, 0};      // Open -> high -> low -> close.
const Bar high_third_bar{103, 112, 101, 104, 10, 60000};  // Open -> low -> high -> close.

bool expect_count(const std::string& name, std::size_t got, std::size_t want) {
    if (got == want) return true;
    ++failures;
    std::fprintf(stderr, "NOT COMPARED: %s: expected %zu, got %zu\n", name.c_str(), want, got);
    return false;
}

bool stop_fills_match(const PineStrategyConfig& config, const Bar& bar,
                      const std::vector<std::size_t>& expected) {
    Client client(config);
    std::vector<std::size_t> counts;
    client.place = [&](Client& host, int execution) {
        if (execution == 1) host.strategy_entry("stop", true, na<double>(), 105, 1);
        counts.push_back(host.fills.size());
    };
    client.walk({bar});
    CHECK(client.last_error().empty());
    if (!expect_count("script executions", counts.size(), expected.size())
        || !expect_count("stop fills", client.fills.size(), 1)) return false;
    const auto& fill = client.fills.front();
    return fill.request().label == "stop" && fill.opened_units == 1
        && fill.interval_open_ms() == bar.timestamp && fill.cursor.point.path_phase == NativePathPhase::High
        && counts == expected;
}

void stop_next_crossing() {
    CHECK(stop_fills_match(history_config(), high_second_bar, {0, 1, 1, 1}));
    CHECK(stop_fills_match(history_config(), high_third_bar, {0, 0, 1, 1}));

    // Version 5 rule 1: the opening reply and the stop on the way
    // to the high must not both inherit the destination of the move.
    Client client(history_config());
    client.place = [](Client& host, int execution) {
        if (execution != 1) return;
        host.strategy_order("at open", true, 1);
        host.strategy_order("on the way", true, 1, na<double>(), 105);
    };
    client.walk({high_second_bar});
    CHECK(client.last_run_status() == 0 && client.last_error().empty());
    if (!expect_count("opening and crossing fills", client.fills.size(), 2)) return;
    const auto& opening = client.fills[0];
    const auto& crossing = client.fills[1];
    CHECK(opening.request().label == "at open" && opening.resolved_price == 100);
    CHECK(opening.cursor.point.path_phase == NativePathPhase::Open);
    CHECK(crossing.request().label == "on the way" && crossing.resolved_price == 105);
    CHECK(crossing.cursor.point.path_phase == NativePathPhase::High);
    CHECK(crossing.cursor.t > 0 && crossing.cursor.t < 1);
}

bool market_fill_at(const native_order::ExecutionAppliedEvent& fill, const char* id,
                    const Bar& bar, double price) {
    return fill.request().label == id && fill.opened_units == 1
        && fill.interval_open_ms() == bar.timestamp && fill.resolved_price == price;
}

bool market_fill_at(const native_order::ExecutionAppliedEvent& fill, const char* id,
                    const Bar& bar, NativePathPhase phase, double price) {
    return market_fill_at(fill, id, bar, price) && fill.cursor.point.path_phase == phase;
}

void four_entries() {
    auto config = history_config();
    config.pyramiding = 4;
    config.initial_capital = 10000;
    Client client(config);
    const char* const ids[]{"first", "second", "third", "fourth"};
    client.place = [&](Client& host, int execution) {
        if (host.reads.back().index == 0 && execution <= 4)
            host.strategy_entry(ids[execution - 1], true, na<double>(), na<double>(), 1);
    };
    const auto& first = high_second_bar;
    const auto& next = high_third_bar;
    client.walk({first, next});
    CHECK(client.last_error().empty());
    if (!expect_count("market entry fills", client.fills.size(), 4)) return;
    // Measured on TradingView with owned scripts (2026-12-07), 1-minute: each
    // history-tick execution fills at its own tick; the close run fills at the
    // next bar's open (#1356). The first bar walks open, high, low, close.
    // The cursor names the next leg. Count the calculations seen at settlement.
    CHECK(client.calculations_at_fill[0] == 1 && market_fill_at(client.fills[0], ids[0], first, first.open));
    CHECK(client.calculations_at_fill[1] == 2 && market_fill_at(client.fills[1], ids[1], first, first.high));
    CHECK(client.calculations_at_fill[2] == 3 && market_fill_at(client.fills[2], ids[2], first, first.low));
    CHECK(market_fill_at(client.fills[3], ids[3], next, NativePathPhase::Open, next.open));
}

void terminal_next_open() {
    Client client(history_config());
    client.place = [](Client& host, int execution) {
        if (host.reads.back().index == 0 && execution == 4)
            host.strategy_entry("terminal", true, na<double>(), na<double>(), 1);
    };
    const auto& next = high_third_bar;
    client.walk({high_second_bar, next});
    CHECK(client.last_error().empty());
    if (!expect_count("terminal entry fills", client.fills.size(), 1)) return;
    CHECK(market_fill_at(client.fills[0], "terminal", next, NativePathPhase::Open, next.open));
}

void coof_pooc_count() {
    const auto matches = [](bool coof, bool pooc) {
        auto config = history_config();
        config.calc_on_order_fills = coof;
        config.process_orders_on_close = pooc;
        return stop_fills_match(config, high_third_bar, {0, 0, 1, 1});
    };
    CHECK(matches(false, false));
    CHECK(matches(true, false));
    CHECK(matches(false, true));
    CHECK(matches(true, true));
}

void coverage_per_bar() {
    Client client(history_config());
    const std::vector<Bar> bars{high_second_bar, high_third_bar};
    client.walk(bars, "1", "1", false);
    CHECK(client.last_error().empty());
    const auto& rows = client.history_tick_coverage();
    if (!expect_count("chart rows", rows.size(), bars.size())) return;
    for (const auto& bar : bars) {
        std::size_t matches = 0;
        for (const auto& row : rows) {
            if (row.chart_open_ms != bar.timestamp) continue;
            ++matches;
            CHECK(row.bodies == 4);
        }
        expect_count("rows for chart open " + std::to_string(bar.timestamp), matches, 1);
    }
}

void tail_keeps_history() {
    Client complete(history_config()), host(history_config());
    complete.walk({high_second_bar, high_third_bar});
    CHECK(complete.last_error().empty());
    // Derived from rule 1 and rule 24 (machine play); no TradingView reading
    if (!expect_count("complete chart", complete.reads.size(), 8)) return;
    CHECK(complete.reads.back().quote == high_third_bar.close);
    CHECK(host.set_realtime_tail(true, 10));
    CHECK(host.set_probe_suppress_tail_logic(true));
    host.walk({high_second_bar, high_third_bar});
    CHECK(host.last_error().empty());
    // The host explicitly suppresses only the final close. Compare the
    // prefix with the complete walk, without predicting a live tick.
    const auto& rows = host.history_tick_coverage();
    if (!expect_count("tail chart rows", rows.size(), 2)
        || !expect_count("all but the suppressed close", host.reads.size(), complete.reads.size() - 1)) return;
    for (std::size_t i = 0; i < host.reads.size(); ++i) {
        CHECK(host.reads[i].index == complete.reads[i].index);
        CHECK(host.reads[i].quote == complete.reads[i].quote);
    }
    CHECK(rows.front().bodies == 4 && rows.back().bodies == 4 - 1);
    const auto* warnings = strategy_get_run_warnings(static_cast<BacktestEngine*>(&host));
    CHECK(warnings && std::string(warnings).find("history_tick_coverage") != std::string::npos);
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
    for (auto storage : {PineVaripStorage::StoreBacked, PineVaripStorage::Unknown}) {
        auto root = graph.root(graph.make(sizeof(int)));
        auto config = history_config();
        config.varip_storage = storage;
        Client client(config);
        StrategyOverrides settings{};
        settings.initial_capital = 10000;
        client.set_strategy_override(settings);
        client.place = [&](Client&, int) {
            const auto object = graph.edge(root, 0);
            graph.set_scalar(object, graph.scalar<int>(object) + 1);
        };
        client.walk(chart);
        // Derived from rule 1, rule 23 and rule 24 (machine play); no TradingView reading
        CHECK(client.last_error().empty() && client.last_run_status() == 0);
        CHECK(client.reads.size() == 12 && client.snapshots == 3 && client.commits == 3);
        CHECK(client.ordinary == 13 && client.persistent == 22);
        for (std::size_t i = 0; i < client.reads.size(); ++i) {
            CHECK(client.reads[i].ordinary == 11 + static_cast<int>(i / 4));
            CHECK(client.reads[i].persistent == 11 + static_cast<int>(i));
        }
        CHECK(graph.scalar<int>(graph.edge(root, 0)) == 12);
        graph.drop_root(root);
    }
    Client scalar(history_config());
    scalar.walk(chart);
    CHECK(scalar.last_error().empty() && scalar.persistent == 22);
}

void projected_timing() {
    NativeBeginArgs args{};
    args.bars = chart.data(); args.n = static_cast<int>(chart.size());
    args.input_tf = args.script_tf = "1";
    {
        PineExecutionAdapter adapter;
        auto config = history_config();
        config.calc_on_every_history_tick = true;
        config.process_orders_on_close = config.calc_on_order_fills = true;
        const auto spec = adapter.project(config, {}, args);
        CHECK(spec.exact_waypoint_execution && spec.intrabar.is_none());
        // expectation corrected: EveryModeledPoint -> EachPointBeforeClose, because the first word
        // asks for a calculation behind each fill as well ("EveryModeledPoint is
        // EachFill | EachPoint", native_run_spec.hpp), and this run has none. Its closing
        // calculation is the one of the last point ("at the price where the bar closes the
        // closing calculation is the only one", the same header): twelve for three bars above.
        CHECK(spec.calculation == NativeCalculationTrigger::EachPointBeforeClose);
        CHECK(spec.max_recalculations_per_point == 0);
        // expectation corrected: NextEligiblePoint -> AfterCalculation, because "The Pine adapter
        // projects process_orders_on_close onto AfterCalculation" (native_run_spec.hpp).
        CHECK(spec.close_execution == NativeCloseExecution::AfterCalculation);
    }
    PineStrategyConfig omitted{};
    CHECK(!omitted.calc_on_every_history_tick);
    PineExecutionAdapter adapter;
    args.is_stream = true;
    // The bars at the start of a live stream have history ticks, so each has its row. The order walk
    // plays their four points; the driver, which the live bars use too, calculates once a bar.
    const auto live = adapter.project(history_config(), {}, args);
    CHECK(live.calculation == NativeCalculationTrigger::BarClose && !live.exact_waypoint_execution);
    // expectation corrected: 0 rows -> one a bar, because these bars are history
    // (docs/pages/streaming.md, "every confirmed historical input bar").
    CHECK(adapter.history_tick_coverage().size() == chart.size());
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
        // Derived from rule 24; the old value had no TradingView reading
        auto config = history_config();
        config.process_orders_on_close = true;
        config.calc_on_order_fills = true;
        const auto actual = adapter.project(config, staged, args);
        // expectation corrected: NextEligiblePoint -> AfterCalculation, and
        // EveryModeledPoint -> EachPointBeforeClose, as above.
        CHECK(actual.close_execution == NativeCloseExecution::AfterCalculation);
        CHECK(actual.calculation == NativeCalculationTrigger::EachPointBeforeClose);
        CHECK(actual.max_recalculations_per_point == 0);
        CHECK(actual.exact_waypoint_execution);
        CHECK(adapter.history_tick_coverage().size() == chart.size());
    }
}

void fill_calculation_mark() {
    PineStrategyConfig config{};
    config.calc_on_order_fills = true;
    config.process_orders_on_close = false;
    Client client(config);
    client.place = [](Client& h, int execution) {
        if (execution == 1) h.strategy_entry("long", true, na<double>(), na<double>(), 1);
    };
    auto bars = chart;
    bars[1].close = 103.4;
    client.walk(bars);
    // Derived from rule 3 (machine play); no TradingView reading
    CHECK(client.last_error().empty());
    if (!expect_count("three closes and one opening fill", client.reads.size(), 4)) return;
    CHECK(client.reads[0].index == 0 && !client.reads[0].fill_recalculation);
    CHECK(client.reads[1].index == 1 && client.reads[1].fill_recalculation);
    CHECK(client.reads[1].size == 1 && client.reads[1].entry_price == chart[1].open);
    // Derived from rule 1 and rule 23 (machine play); no TradingView reading
    CHECK(client.reads[1].quote == bars[1].close);
    CHECK(client.reads[1].lot_profit == 0 && client.reads[1].gross == 0);
    CHECK(client.reads[2].index == 1 && !client.reads[2].fill_recalculation);
    CHECK(client.reads[2].lot_profit == -1 && client.reads[2].gross == -1);
    CHECK(client.reads[3].index == 2 && !client.reads[3].fill_recalculation);
}

// strategy.default_entry_qty takes its share of the equity at the price of the calculation, here at the open, the high,
// the low and the close of the first bar, as in version 1.16.0 (sizing_snapshot() in src/source/pine_adapter.cpp
// there). Fifty units from 100 have won 100 at 102, lost 200 at 96 and lost 50 at 99.
void default_size_at_each_price() {
    auto config = history_config();
    config.initial_capital = 10000;
    config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    config.default_qty_value = 100;
    Client client(config);
    std::vector<double> sizes;
    client.place = [&](Client& h, int execution) {
        if (execution == 1) h.strategy_entry("long", true, na<double>(), na<double>(), 50);
        if (execution <= 4) sizes.push_back(h.default_entry_qty(100));
    };
    client.walk(chart);
    CHECK(client.last_error().empty());
    CHECK((sizes == std::vector<double>{100, 101, 98, 99.5}));
}

void magnifier_coverage_rows() {
    struct Window {
        int open, end, available_from, slots, points;
        const char* phase;
    };
    const auto check = [](const char* session, const char* input, const char* script, int step,
                          const char* input_clock, const char* lower_clock,
                          const std::vector<Window>& want) {
        std::vector<Bar> feed;
        for (int t = want.front().open; t < want.back().end; t += step)
            feed.push_back({10, 12, 9, 11, 1, t});
        NativeBeginArgs args{};
        args.bars = feed.data(); args.n = static_cast<int>(feed.size());
        args.input_tf = input; args.script_tf = script; args.bar_magnifier = true;
        StagedConfiguration staged{};
        staged.syminfo.session = session;
        staged.syminfo.timezone = "UTC";
        PineExecutionAdapter projector;
        std::string error;
        try {
            (void)projector.project(history_config(), staged, args);
        } catch (const std::exception& e) {
            error = e.what();
        }
        CHECK(error.empty());
        const auto& rows = projector.history_tick_coverage();
        if (!expect_count("magnified chart rows", rows.size(), want.size())) return;
        for (std::size_t i = 0; i < want.size(); ++i) {
            const auto& row = rows[i];
            const auto& w = want[i];
            CHECK(row.chart_open_ms == w.open && row.chart_end_ms == w.end);
            CHECK(row.available_from_ms == w.available_from && row.available_to_ms == w.end);
            CHECK(!row.missing_from_ms && !row.missing_to_ms);
            CHECK(row.session == session && row.timezone == "UTC");
            CHECK(row.required_input_clock == input_clock && row.actual_input_clock == input_clock);
            CHECK(row.lower_clock == lower_clock && row.path_kind == "retained lower");
            CHECK(row.phase == w.phase && row.reason.empty());
            CHECK(row.required_slots == w.slots && row.actual_slots == w.slots);
            CHECK(row.required_points == w.points && row.actual_points == w.points);
            CHECK(!row.bodies && row.observations.empty());
        }
    };
    constexpr int m = 60000;
    // derived from the rule; the old value had no TradingView reading
    // expectation corrected: 29/33 -> 28/32, because consecutive opens and closes match.
    check("24x7", "1", "15", m, "1m", "2m",
          {{0, 15 * m, 0, 7, 28, "aligned open"},
           {15 * m, 30 * m, 14 * m, 8, 32, "starts with straddler"}});
    for (const char* session : {"24x7", "0007-0052"})
        check(session, "10S", "1", 10000, "10s", "10s",
              {{8 * m, 9 * m, 8 * m, 6, 24, "aligned open"}});
    // The slot from minute 21 to 23 belongs to the middle bar. The last
    // slot trades only from minute 51 to the session close at minute 52.
    // derived from the rule; the old value had no TradingView reading
    // expectation corrected: 29/33/32 -> 28/32/32, because the two boundary prices match.
    check("0007-0052", "1", "15", m, "1m", "2m",
          {{7 * m, 22 * m, 7 * m, 7, 28, "aligned open"},
           {22 * m, 37 * m, 21 * m, 8, 32, "starts with straddler"},
           {37 * m, 52 * m, 37 * m, 8, 32, "aligned open"}});
}

// "One calculation at every halt of rule 1, whether something has filled or not, and no extra one after a fill."
void closing_jump_and_flat_open() {
    std::vector<Bar> minutes;
    for (int i = 0; i < 15; ++i) minutes.push_back({50, 51, 49, 50, 1, i * 60000});
    for (int i : {12, 13}) minutes[i] = {53.2, 53.2, 53.2, 53.2, 0, i * 60000};
    for (double close : {53.2, 53.0}) {
        minutes[14] = {53.2, 57, 53, close, 1, 14 * 60000};
        Client jump(history_config());
        jump.walk(minutes, "1", "15", true);
        CHECK(jump.last_error().empty());
        // expectation corrected: 28 -> 29, because a distinct chart close
        // follows the last smaller close on the every-tick schedule (rule 24).
        const int bodies = 7 * 4 + (close != 53.2);
        if (!expect_count("closing jump", jump.reads.size(), bodies)) continue;
        CHECK(jump.reads[23].quote == 50);
        CHECK(jump.reads[24].quote == 53.2 && jump.reads[25].quote == 53.2);
        CHECK(jump.reads[26].quote == 53.2);
        CHECK(jump.reads[27].quote == 53.2);
        CHECK(jump.reads.back().quote == close && jump.reads.back().last);
        if (expect_count("closing bar", jump.history_tick_coverage().size(), 1)) {
            const auto& row = jump.history_tick_coverage().front();
            CHECK(row.actual_points == bodies);
            CHECK(row.bodies == bodies);
        }
    }

    for (int i : {12, 13, 14}) minutes[i] = {58, 58, 58, 58, 0, i * 60000};
    Client flat(history_config());
    flat.walk(minutes, "1", "15", true);
    CHECK(flat.last_error().empty());
    if (expect_count("flat last child", flat.reads.size(), 28)) {
        CHECK(flat.reads[23].quote == 50);
        CHECK(flat.reads[24].quote == 58 && flat.reads[24].last);
        CHECK(flat.reads[25].quote == 58 && flat.reads[26].quote == 58);
        CHECK(flat.reads[27].quote == 58 && flat.reads[27].last);
    }
}

void magnifier_ownership() {
    closing_jump_and_flat_open();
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
    // Recorded on TradingView (2026-12-15): a smaller bar belongs to the chart bar in which it ends.
    CHECK(lower && lower->bars.size() == 30);
    if (lower && lower->bars.size() == 30) {
        for (int phase : {0, 1}) {
            const auto& straddler = lower->bars[phase * 15 + 7];
            CHECK(straddler.timestamp == minutes[phase * 30 + 15].timestamp);
            CHECK(straddler.open == minutes[phase * 30 + 14].open);
            CHECK(straddler.close == minutes[phase * 30 + 15].close);
        }
    }
    client.walk(minutes, "1", "15", true);
    CHECK(client.last_error().empty());
    // expectation corrected: 122 -> 124, because each closing jump
    // has a calculation at both ends (rule 24).
    constexpr int bodies = 2 * (29 + 33);
    CHECK(client.reads.size() == bodies);
    const auto& coverage = client.history_tick_coverage();
    CHECK(coverage.size() == 4);
    if (client.reads.size() != bodies || coverage.size() != 4) return;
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
        if (want.back() != minutes[at + 14].close) want.push_back(minutes[at + 14].close);
        CHECK(coverage[b].actual_points == (later ? 33 : 29));
        CHECK(coverage[b].bodies == static_cast<int>(want.size()));
        CHECK(coverage[b].actual_slots == (later ? 8 : 7));
        for (double quote : want) {
            CHECK(client.reads[execution].index == b);
            CHECK(client.reads[execution++].quote == quote);
        }
    }
    magnifier_coverage_rows();
}

void flat_intrabar_inside_chart_bar() {
    std::vector<Bar> minutes;
    for (int i = 0; i < 15; ++i)
        minutes.push_back({10, 12, 9, 11, 1, i * 60000});
    for (int i : {4, 5}) minutes[i] = {20, 20, 20, 20, 0, i * 60000};
    Client client(history_config());
    client.set_syminfo_session("24x7");
    client.set_syminfo_timezone("UTC");
    client.walk(minutes, "1", "15", true);
    const auto& rows = client.history_tick_coverage();
    if (!expect_count("chart rows with a flat intrabar", rows.size(), 1)) return;
    const auto& row = rows.front();
    CHECK(row.reason.empty() && client.last_error().empty());
    CHECK(row.path_kind == "retained lower" && !row.missing_from_ms && !row.missing_to_ms);
    CHECK(row.required_slots == 7 && row.actual_slots == 7);
    // "An extreme is a price for the trails also when the bar opened at that very price."
    CHECK(row.required_points == 28 && row.actual_points == 28 && row.bodies == 28);
    if (!expect_count("history ticks with a flat intrabar", client.reads.size(), 28)) return;
    for (int i = 8; i < 12; ++i) CHECK(client.reads[i].quote == 20);
    CHECK(client.reads[12].quote == 10);
}

void resting_stop_across_quiet_minutes() {
    constexpr int minute = 60000;
    const Bar crossing{44, 49, 43, 47, 1, 7 * minute};
    std::vector<Bar> feed{
        {40, 43, 39, 42, 1, 0},
        {42, 45, 41, 43, 1, minute},
        crossing,
    };
    // The next chart bar seals the first one after its quiet tail.
    for (int t = 10; t < 20; ++t)
        feed.push_back({47, 50, 46, 49, 1, t * minute});
    Client client(history_config());
    client.set_syminfo_session("24x7");
    client.set_syminfo_timezone("UTC");
    client.fixture_retain_all_events();
    client.place = [](Client& host, int execution) {
        if (execution == 1) host.strategy_entry("resting", true, na<double>(), 48, 1);
    };
    client.walk(feed, "1", "10", true);
    const auto& rows = client.history_tick_coverage();
    if (client.last_run_status() != 0 || !client.last_error().empty()
        || rows.empty() || !rows.front().reason.empty()) {
        std::fprintf(stderr, "EGAP RED: reason=%s; error=%s; NOT COMPARED: expected a complete run, got status %d\n",
                     rows.empty() ? "no coverage row" : rows.front().reason.c_str(),
                     client.last_error().c_str(), client.last_run_status());
        ++failures;
        return;
    }
    if (!expect_count("chart bars", rows.size(), 2)) return;
    const auto& row = rows.front();
    CHECK(row.path_kind == "retained lower" && !row.missing_from_ms && !row.missing_to_ms);
    CHECK(row.required_slots == 3 && row.actual_slots == 3);
    CHECK(row.required_points == 12 && row.actual_points == 12 && row.bodies == 12);
    CHECK(row.chart_open_ms == 0 && row.chart_end_ms == 10 * minute);
    CHECK(row.available_from_ms == 0 && row.available_to_ms == 8 * minute);

    std::vector<NativeDriverPoint> path;
    for (const auto& event : client.native_events(0))
        if (event.driver) path.push_back(*event.driver);
    if (!expect_count("served points", path.size(), 4 * feed.size())
        || !expect_count("history calculations", client.reads.size(), path.size())
        || !expect_count("resting stop fills", client.fills.size(), 1)) return;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const auto& bar = feed[i / 4];
        const double prices[]{bar.open, bar.low, bar.high, bar.close};
        CHECK(path[i].coordinate.source_price_time_ms == bar.timestamp);
        CHECK(path[i].raw_price == prices[i % 4] && client.reads[i].quote == prices[i % 4]);
    }
    const auto& fill = client.fills.front();
    CHECK(fill.request().label == "resting" && fill.resolved_price == 48);
    CHECK(fill.cursor.point.source_price_time_ms == crossing.timestamp);
    CHECK(fill.cursor.point.path_phase == NativePathPhase::High);
}

void incomplete_or_unmeasured_window() {
    resting_stop_across_quiet_minutes();
    flat_intrabar_inside_chart_bar();
    // expectation corrected: missing lower feed -> four calculations, because the chart bar is one complete piece.
    // Derived from src/source/magnifier_intrabars.cpp:264; the old value had no TradingView reading.
    // Sixty seconds are the chart's one minute in another word.
    for (const char* input : {"1", "60S"}) {
        Client chart_only(history_config());
        chart_only.walk({{10, 10, 10, 10, 1, 0}}, input, "1", true);
        const auto& chart_rows = chart_only.history_tick_coverage();
        if (!expect_count("chart input rows", chart_rows.size(), 1)) continue;
        const auto& row = chart_rows.front();
        CHECK(chart_only.last_run_status() == 0 && chart_only.last_error().empty());
        CHECK(row.reason.empty() && row.path_kind == "chart OHLC only");
        CHECK(row.required_input_clock == "1m" && row.actual_input_clock == "1m");
        CHECK(row.required_slots == 0 && row.actual_slots == 0);
        CHECK(row.required_points == 4 && row.actual_points == 4 && row.bodies == 4);
        CHECK(!row.missing_from_ms && !row.missing_to_ms);
        expect_count("chart input calculations", chart_only.reads.size(), 4);
    }
    for (int which : {1, 2, 3}) {
        const bool late = which == 1, seventeen_minutes = which == 2, flat = which == 3;
        std::vector<Bar> feed;
        const int step = late || flat ? 10000 : 60000;
        for (int t = late ? 10000 : 0; t < (seventeen_minutes ? 17 : 1) * 60000; t += step)
            feed.push_back({10, 10, 10, 10, flat && t == 0 ? 0.0 : 1.0, t});
        Client client(history_config());
        client.walk(feed, step == 60000 ? "1" : "10S", seventeen_minutes ? "17" : "1", true);
        const auto& coverage = client.history_tick_coverage();
        if (!expect_count("input admission rows", coverage.size(), 1)) continue;
        const auto& row = coverage.front();
        if (seventeen_minutes || flat) {
            const int slots = seventeen_minutes ? 8 : 6;
            // "One calculation at every halt of rule 1, whether something has filled or not, and no extra one after a fill."
            const int points = 4 * slots;
            const char* name = seventeen_minutes ? "17-minute chart" : "one-minute chart with a flat intrabar";
            if (row.bodies)
                std::fprintf(stdout, "%s bodies: %d\n", name, *row.bodies);
            else
                std::fprintf(stdout, "%s bodies: NOT COMPARED (expected %d, got none)\n", name, points);
            CHECK(client.last_run_status() == 0 && client.last_error().empty());
            CHECK(row.reason.empty() && row.path_kind == "retained lower");
            CHECK(row.required_slots == slots && row.actual_slots == slots);
            CHECK(row.required_points == points && row.actual_points == points);
            CHECK(row.bodies == points);
            expect_count(std::string(name) + " reads", client.reads.size(), points);
            continue;
        }
        // expectation corrected: 6 slots and 24 points -> 5 and 20, because
        // the first ten seconds had no trades.
        CHECK(client.last_run_status() == 0 && client.last_error().empty());
        CHECK(row.reason.empty() && row.path_kind == "retained lower");
        CHECK(row.required_input_clock == "10s" && row.actual_input_clock == "10s");
        CHECK(row.chart_open_ms == 0 && row.available_from_ms == 10000);
        CHECK(!row.missing_from_ms && !row.missing_to_ms);
        CHECK(row.required_slots == 5 && row.actual_slots == 5);
        CHECK(row.required_points == 20 && row.actual_points == 20 && row.bodies == 20);
        expect_count("reads after a quiet open", client.reads.size(), 20);
    }

    std::vector<Bar> feed;
    for (int i = 0; i < 15; ++i) {
        const double open = 100 + 2 * i;
        feed.push_back({open, open + 1, open - 1, open, 1, i * 120000});
    }
    Client client(history_config());
    client.set_syminfo_session("24x7");
    client.set_syminfo_timezone("UTC");
    client.walk(feed, "2", "30", true);
    const auto& rows = client.history_tick_coverage();
    if (!expect_count("chart rows with two-minute input", rows.size(), 1)) return;
    const auto& row = rows.front();
    constexpr int points = 24;  // Six five-minute slots give four prints each, with no boundary print.
    if (row.bodies)
        std::fprintf(stdout, "two-minute input into five-minute slots bodies: %d\n", *row.bodies);
    else
        std::fprintf(stdout, "two-minute input into five-minute slots bodies: "
                             "NOT COMPARED (expected %d, got none)\n", points);
    CHECK(client.last_run_status() == 0 && client.last_error().empty());
    CHECK(row.reason.empty() && row.path_kind == "retained lower");
    CHECK(!row.missing_from_ms && !row.missing_to_ms);
    CHECK(row.required_slots == 6 && row.actual_slots == 6);
    CHECK(row.required_points == points && row.actual_points == points);
    CHECK(row.bodies == points);
    if (expect_count("reads with two-minute input", client.reads.size(), points)) {
        // The input from minute four to six opens the second slot.
        CHECK(client.reads[3].quote == feed[1].close && client.reads[4].quote == feed[2].open);
    }

    const auto path = tradingview_magnifier_bars(feed.data(), static_cast<int>(feed.size()),
                                                "2", "30", "24x7", "UTC");
    // The 30-minute bar owns six five-minute slots and needs no extra open or close.
    if (!expect_count("standalone five-minute bars", path.size(), 6)) return;
    CHECK(path[0].close == feed[1].close);
    CHECK(path[1].open == feed[2].open);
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
        case Close::ReissuedExit:
            h.strategy_exit("protect", "seed", absent, 105);
            break;
        case Close::Immediately: h.strategy_close("", "", absent, absent, true); break;
        }
        // The rule is recorded on TradingView.
        // expectation corrected: 0 -> 4 for an immediate close at an extreme.
        // All calls here trade after this calculation, at this same price.
        CHECK(h.fills.size() == before && h.visible_size() == (short_side ? -4 : 4));
        CHECK(h.physical_position().signed_units == (short_side ? -4 : 4));
    };
    walk_quarter_chart(client);
    CHECK(client.last_error().empty());
    CHECK(client.fills.size() == 2 && client.reads.size() == 12);
    if (client.fills.size() != 2 || client.reads.size() != 12) return;
    const auto& fill = client.fills[1];
    CHECK(fill.closed_units == (form == Close::PartialWithCap ? 1 : 4));
    // The rule is recorded on TradingView.
    // The fill belongs to the price of the sixth calculation and is visible
    // at the seventh.
    CHECK(fill.resolved_price == 106);
    CHECK(fill.resolved_price == client.reads[5].quote);
    // Derived from version 5 rule 1; the earlier phase was not measured.
    CHECK(fill.cursor.point.path_phase == NativePathPhase::High);
    CHECK(client.reads[6].size == (form == Close::PartialWithCap ? 3 : 0));
    // expectation corrected (#1356): 102 -> 100, because execution 1's entry now fills at that execution's point.
    CHECK(client.reads[6].average == (form == Close::PartialWithCap ? 100 : 0));
}

// Measured on TradingView with owned scripts (2026-12-01, UTC) on a 15-minute
// 24x7 UTC chart (BTCUSDT): a market order a history-tick execution placed
// before the bar's close fills at that execution's point.
// With limit_entry, an entry of the close's id also waits at a limit far
// below. The close doesn't wait for it: it fills at its own execution's point.
// Recorded on TradingView, 2026-12-13, on both sides, with a calculation on
// every history tick. The closes of "B" and "old" after it are derived.
void fifo_site_across_executions(bool limit_entry) {
    auto config = history_config();
    config.pyramiding = 6;
    config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    config.default_qty_value = 100;
    Client client(config);
    const double absent = na<double>();
    client.place = [&](Client& h, int execution) {
        if (execution <= 3) {
            const char* ids[]{"old", "A", "B"};
            h.strategy_entry(ids[execution - 1], true, absent, absent, execution + 1);
        }
        if (execution == 5) {
            CHECK(h.reads.back().size == 9);
            if (limit_entry) h.strategy_entry("A", true, 50, absent, 1);
            h.strategy_close("A", "", absent, absent, false, 7);
        }
        if (execution == 7) {
            CHECK(h.reads.back().size == 6);
            h.strategy_close("B", "", absent, absent, false, 7);
        }
        if (execution == 8) {
            CHECK(h.reads.back().size == 2);
            h.strategy_close("old", "", absent, absent, false, 7);
        }
    };
    walk_quarter_chart(client);
    CHECK(client.last_error().empty());
    CHECK(client.fills.size() == 6U);
    if (client.fills.size() != 6U) return;
    // expectation corrected (#1356): 106 -> 104, because execution 5's close now fills at that execution's point.
    CHECK(client.fills[3].resolved_price == 104 && client.fills[3].closed_units == 3);
    const auto& b = client.fills[4];
    // expectation corrected (#1356): 103 -> 98, because execution 7's close now fills at that execution's point.
    CHECK(b.resolved_price == 98 && b.closed_units == 4);
    CHECK(client.fills.back().closed_units == 2);
    CHECK(client.visible_size() == 0);
    CHECK(client.get_trade(0).entry_id == "old" && client.get_trade(0).qty == 2);
}

void fifo_site_within_execution() {
    auto config = history_config();
    config.pyramiding = 3;
    Client client(config);
    const double absent = na<double>();
    client.place = [&](Client& h, int execution) {
        if (execution == 1 || execution == 2)
            h.strategy_entry(execution == 1 ? "A" : "B", true, absent, absent, 2);
        if (execution != 5) return;
        CHECK(h.reads.back().size == 4);
        h.strategy_close("A", "", absent, absent, false, 7);
        h.strategy_close("B", "", absent, absent, false, 7);
    };
    client.walk(chart);
    CHECK(client.last_error().empty());
    if (!expect_count("two entries and one close", client.fills.size(), 3)) return;
    const auto& close = client.fills.back();
    CHECK(client.calculations_at_fill.back() == 5);
    CHECK(close.interval_open_ms() == chart[1].timestamp && close.resolved_price == chart[1].open);
    CHECK(close.closed_units == 2 && close.opened_units == 0);
    CHECK(client.visible_size() == 2);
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
        // Version 5 rules 23 and 24: barstate.isnew and isconfirmed are true on every history run.
        CHECK(r.first && r.last && r.push);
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

void daily_slots_on_weekly_chart() {
    std::vector<Bar> bars;
    for (int day = 0; day != 7; ++day) {
        const double open = 100 + day;
        bars.push_back({open, open + 1, open - 3, open - 1, 1, kUtcOpen + day * kDayMs});
    }
    Client host(history_config());
    host.set_syminfo_session("24x7");
    host.set_syminfo_timezone("UTC");
    host.walk(bars, "1D", "1W", true);
    CHECK(host.last_error().empty());
    const auto& coverage = host.history_tick_coverage();
    // Derived from rule 1 and rule 24 (machine play); no TradingView reading
    if (!expect_count("weekly chart", coverage.size(), 1)
        || !expect_count("daily halts", host.reads.size(), 28)) return;
    const auto& row = coverage.front();
    CHECK(row.required_input_clock == "1D" && row.actual_input_clock == "1D" && row.lower_clock == "1D");
    CHECK(row.required_slots == 7 && row.actual_slots == 7 && row.bodies == 28);
    CHECK(row.required_points == 28 && row.actual_points == 28 && row.reason.empty());
    CHECK(row.available_from_ms == kUtcOpen && row.available_to_ms == kUtcOpen + 7 * kDayMs);
    for (std::size_t day = 0; day < bars.size(); ++day) {
        const auto& b = bars[day];
        const double path[]{b.open, b.high, b.low, b.close};
        for (std::size_t j = 0; j < 4; ++j)
            CHECK(host.reads[4 * day + j].index == 0 && host.reads[4 * day + j].quote == path[j]);
    }
}

void supplied_lower_labels() {
    std::vector<Bar> bars;
    for (int day = 0; day < 7; ++day) {
        const auto stamp = kUtcOpen + day * kDayMs;
        bars.push_back({100, 101, 97, 99, 1, stamp + (day == 1 ? kHourMs : 0)});
        if (day == 2) bars.push_back({110, 111, 107, 109, 1, stamp + 12 * kHourMs});
    }
    Client host(history_config());
    host.set_syminfo_session("24x7");
    host.set_syminfo_timezone("UTC");
    host.walk(bars, "1D", "1W", true);
    CHECK(host.last_error().empty());
    const auto& coverage = host.history_tick_coverage();
    // Derived from rule 1 and rule 24 (machine play); no TradingView reading
    if (!expect_count("one chart bar", coverage.size(), 1)
        || !expect_count("supplied lower halts", host.reads.size(), 4 * bars.size())) return;
    const auto& row = coverage.front();
    CHECK(row.reason.empty() && row.bodies == static_cast<int>(host.reads.size()));
    CHECK(row.required_slots == static_cast<int>(bars.size()) && row.actual_slots == row.required_slots);
    CHECK(row.required_points == row.bodies && row.actual_points == row.bodies);
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& b = bars[i];
        CHECK(host.reads[4 * i].quote == b.open);
        CHECK(host.reads[4 * i + 1].quote == b.high);
        CHECK(host.reads[4 * i + 2].quote == b.low);
        CHECK(host.reads[4 * i + 3].quote == b.close);
    }
}

void history_rate_at_chart_open() {
    auto config = history_config();
    config.calc_on_order_fills = true;
    config.default_qty_type = static_cast<int>(QtyType::CASH);
    config.default_qty_value = 600;
    Client host(config);
    const std::int64_t times[]{kUtcOpen, kUtcOpen + 30000};
    const double rates[]{2, 3};
    CHECK(host.set_account_currency_fx_series(times, rates, 2));
    std::vector<Bar> feed;
    for (int i = 0; i < 12; ++i)
        feed.push_back({100, 101, 98, 100, 1, kUtcOpen + i * 10000});
    host.place = [](Client& h, int execution) {
        if (execution == 17 || execution == 25) h.strategy_entry("cash", true);
        if (execution == 21) h.strategy_close("cash");
    };
    host.walk(feed, "10S", "1", true);
    CHECK(host.last_error().empty());
    // Derived from rule 1, rule 2, rule 3, rule 7, rule 17, rule 18 and rule 24 (machine play); no TradingView reading
    if (!expect_count("two chart bars", host.reads.size(), 48)
        || !expect_count("entry, close, entry", host.fills.size(), 3)) return;
    CHECK(host.fills[0].opened_units == 3);
    CHECK(host.fills[1].closed_units == 3);
    CHECK(host.fills[2].opened_units == 2);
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

// Without a fixed length each input bar is one chart bar as served (#1451): a
// bar that does not open its session day, or two bars inside one day, run as
// they are, each opening at its own stamp. This row has no TradingView side.
void daily_chart_misaligned() {
    calendar_chart_executions("1700-1600", "America/Chicago", "1D",
        {kCmeOpen + kHourMs, kCmeOpen + kDayMs + kHourMs, kCmeOpen + 2 * kDayMs + kHourMs});
    calendar_chart_executions("24x7", "UTC", "1D",
                              {kUtcOpen, kUtcOpen + 12 * kHourMs, kUtcOpen + kDayMs});
}

// HELD (#1430): a daily chart bar outside the declared session has no dated TradingView measurement yet,
// so its rows are not asserted here; they return with one.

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
//   24/7 (BTCUSDT), CME futures (ES1!, NQ1!), a US stock (US_EQ_A), an India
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

const std::vector<Bar> minute_bars{
    {100, 103, 95, 101, 10, 0},       // Open -> high -> low -> close.
    {103, 110, 101, 106, 10, 60000},  // Open -> low -> high -> close.
    {106, 108, 97, 104, 10, 120000},  // Open -> high -> low -> close.
    {110, 114, 109, 112, 10, 180000}  // Open -> low -> high -> close.
};

// Send orders on chart closes. Compare every history point to the full
// walk and every close and fill to the run with history disabled.
void compare_chart_orders(Client& off, Client& reference, Client& actual, const std::vector<Bar>& bars,
                          const std::vector<double>& closing_sizes) {
    CHECK(off.last_error().empty() && off.last_run_status() == 0);
    CHECK(reference.last_error().empty() && reference.last_run_status() == 0);
    CHECK(actual.last_error().empty() && actual.last_run_status() == 0);
    const auto* off_warnings = strategy_get_run_warnings(static_cast<BacktestEngine*>(&off));
    const auto* warnings = strategy_get_run_warnings(static_cast<BacktestEngine*>(&actual));
    CHECK(off_warnings && std::string(off_warnings) == "[]");
    CHECK(off.history_tick_coverage().empty());
    CHECK(warnings && std::string(warnings).find("PF-W1554") == std::string::npos);
    // Derived from rule 24; the old value had no TradingView reading
    CHECK(warnings && std::string(warnings).find("history_tick_coverage") != std::string::npos);
    const auto& rows = actual.history_tick_coverage();
    if (!expect_count("chart rows", rows.size(), bars.size())
        || !expect_count("closing positions", closing_sizes.size(), bars.size())
        || !expect_count("script executions", actual.reads.size(), 4 * bars.size())
        || !expect_count("reference executions", reference.reads.size(), actual.reads.size())
        || !expect_count("reference fills", reference.fills.size(), actual.fills.size())
        || !expect_count("applied fills", actual.fills.size(), off.fills.size())) return;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& b = bars[i];
        CHECK(rows[i].chart_open_ms == b.timestamp && rows[i].bodies == 4);
        CHECK(actual.reads[4 * i + 3].size == closing_sizes[i]);
        const bool low_first = b.open - b.low <= b.high - b.open;
        const double prices[]{b.open, low_first ? b.low : b.high, low_first ? b.high : b.low, b.close};
        for (std::size_t j = 0; j < 4; ++j) {
            const auto& a = actual.reads[4 * i + j];
            const auto& r = reference.reads[4 * i + j];
            CHECK(a.index == r.index && a.quote == r.quote && a.size == r.size);
            CHECK(a.ordinary == r.ordinary && a.persistent == r.persistent);
            CHECK(a.first == r.first && a.last == r.last && a.push == r.push);
            CHECK(a.fill_recalculation == r.fill_recalculation);
            CHECK(a.index == static_cast<int>(i) && a.quote == prices[j]);
            CHECK(a.first && a.last && !a.fill_recalculation);
        }
    }
    for (const auto& read : off.reads) {
        if (read.fill_recalculation) continue;
        const auto& close = actual.reads.at(4 * read.index + 3);
        CHECK(close.index == read.index && close.quote == read.quote && close.size == read.size);
    }
    // Derived from rule 1, rule 3, rule 7, rule 9, rule 13 and rule 24 (machine play); no TradingView reading
    for (const auto* run : {&off, &reference}) {
        for (std::size_t i = 0; i < run->fills.size(); ++i) {
            const auto& a = actual.fills[i];
            const auto& b = run->fills[i];
            CHECK(a.request().label == b.request().label && a.resolved_price == b.resolved_price);
            CHECK(a.interval_open_ms() == b.interval_open_ms() && a.cursor.point.path_phase == b.cursor.point.path_phase);
            CHECK(a.opened_units == b.opened_units && a.closed_units == b.closed_units);
        }
    }
}

void window_history() {
    auto config = history_config();
    Client actual(config);
    Client reference(config);
    config.calc_on_every_history_tick = false;
    Client off(config);
    pf_selected_window_config_v1 window{};
    window.struct_size = sizeof window;
    window.version = 1;
    window.start_ms = minute_bars.front().timestamp;
    window.end_ms = minute_bars.back().timestamp + 60000;
    for (auto* host : {&off, &actual})
        CHECK(strategy_set_selected_window_v1(static_cast<BacktestEngine*>(host), &window) == 0);
    for (auto* host : {&off, &actual, &reference}) {
        host->place = [calls = host == &off ? 1 : 4](Client& h, int execution) {
            if (execution == calls) h.strategy_entry("stop", true, na<double>(), 108, 1);
            if (execution == 3 * calls) h.strategy_close("stop");
        };
        host->walk(minute_bars);
    }
    // Derived from rule 1, rule 3, rule 7, rule 13 and rule 24 (machine play); no TradingView reading
    compare_chart_orders(off, reference, actual, minute_bars, {0, 1, 1, 0});
    if (!expect_count("window fills", actual.fills.size(), 2)) return;
    CHECK(actual.fills[0].resolved_price == 108 && actual.fills[0].interval_open_ms() == minute_bars[1].timestamp);
    CHECK(actual.fills[1].resolved_price == 110 && actual.fills[1].interval_open_ms() == minute_bars[3].timestamp);
    if (!expect_count("reference bars", off.reads.size(), minute_bars.size())
        || !expect_count("reference entry and exit", off.fills.size(), 2)) return;
    for (std::size_t i = 0; i < off.reads.size(); ++i) CHECK(off.reads[i].index == static_cast<int>(i));
    CHECK(off.fills.front().opened_units > 0 && off.fills.back().closed_units > 0);
}

void override_walk_pooc_coof() {
    auto config = history_config();
    config.process_orders_on_close = config.calc_on_order_fills = true;
    Client actual(config);
    config.initial_capital = 10000;
    Client reference(config);
    config.calc_on_every_history_tick = false;
    Client off(config);
    StrategyOverrides overrides{};
    overrides.initial_capital = 10000;
    actual.set_strategy_override(overrides);
    for (auto* host : {&off, &reference, &actual}) {
        host->place = [calls = host == &off ? 1 : 4](Client& h, int execution) {
            if (execution % calls != 0) return;
            if (h.reads.back().index == 0) h.strategy_entry("market", true);
            if (h.reads.back().index == 1) h.strategy_exit("stop", "market", na<double>(), 99);
        };
        host->walk(minute_bars);
    }
    // Derived from rule 1, rule 3, rule 9, rule 13 and rule 24 (machine play); no TradingView reading
    compare_chart_orders(off, reference, actual, minute_bars, {0, 1, 0, 0});
    if (!expect_count("history market and stop", actual.fills.size(), 2)) return;
    CHECK(actual.fills[0].resolved_price == 101 && actual.fills[0].interval_open_ms() == minute_bars[0].timestamp);
    CHECK(actual.fills[1].resolved_price == 99 && actual.fills[1].interval_open_ms() == minute_bars[2].timestamp);
    if (!expect_count("reference market and stop", off.fills.size(), 2)) return;
    const auto& market = off.fills.front();
    CHECK(market.request().label == "market" && market.interval_open_ms() == minute_bars.front().timestamp
          && market.resolved_price == minute_bars.front().close);
    bool stop_recalculated = false;
    for (const auto& read : off.reads)
        if (read.fill_recalculation && read.index == off.fills.back().interval_index()) stop_recalculated = true;
    CHECK(stop_recalculated);
}

// Four 1D bars, each at a midnight UTC open: the daily interval opens of the
// client's default 24x7 session in UTC.
const std::vector<Bar> daily_bars{
    {100, 103, 95, 101, 10, 0},          // Thursday 1970-01-01.
    {103, 110, 101, 106, 10, 86400000},  // Friday 1970-01-02.
    {106, 108, 97, 104, 10, 172800000},  // Saturday 1970-01-03.
    {110, 114, 109, 112, 10, 259200000}  // Sunday 1970-01-04.
};

// Four 1W bars, each at a Monday midnight UTC open: the weekly interval opens
// of the same 24x7 UTC session.
const std::vector<Bar> weekly_bars{
    {100, 103, 95, 101, 10, 345600000},   // Monday 1970-01-05.
    {103, 110, 101, 106, 10, 950400000},  // Monday 1970-01-12.
    {106, 108, 97, 104, 10, 1555200000},  // Monday 1970-01-19.
    {110, 114, 109, 112, 10, 2160000000}  // Monday 1970-01-26.
};

void calendar_walk() {
    const auto run_case = [](const std::vector<Bar>& bars, const char* tf) {
        auto config = history_config();
        Client actual(config);
        config.initial_capital = 10000;
        Client reference(config);
        config.calc_on_every_history_tick = false;
        Client off(config);
        StrategyOverrides overrides{};
        overrides.initial_capital = 10000;
        actual.set_strategy_override(overrides);
        for (auto* host : {&off, &reference, &actual}) {
            host->place = [calls = host == &off ? 1 : 4](Client& h, int execution) {
                if (execution == calls) h.strategy_entry("long", true);
                if (execution == 3 * calls) h.strategy_close("long");
            };
            host->walk(bars, tf, tf, false);
        }
        // Derived from rule 1, rule 3, rule 7 and rule 24 (machine play); no TradingView reading
        compare_chart_orders(off, reference, actual, bars, {0, 1, 1, 0});
        if (!expect_count("calendar fills", actual.fills.size(), 2)) return;
        CHECK(actual.fills[0].resolved_price == 103 && actual.fills[0].interval_open_ms() == bars[1].timestamp);
        CHECK(actual.fills[1].resolved_price == 110 && actual.fills[1].interval_open_ms() == bars[3].timestamp);
        const std::string name = std::string(tf) + " override";
        if (!expect_count(name + " disabled bars", off.reads.size(), bars.size())
            || !expect_count(name + " disabled entry and exit", off.fills.size(), 2)) return;
        for (std::size_t i = 0; i < off.reads.size(); ++i) CHECK(off.reads[i].index == static_cast<int>(i));
        CHECK(off.fills.front().opened_units > 0 && off.fills.back().closed_units > 0);
        // Derived from rule 24 (machine play); no TradingView reading
        if (!expect_count(name + " reference entry and exit", reference.fills.size(), 2)) return;
        CHECK(reference.fills.front().opened_units > 0 && reference.fills.back().closed_units > 0);
    };
    run_case(daily_bars, "1D");
    run_case(weekly_bars, "1W");
}

// Pins current engine behavior on invented bars; not measured on TradingView.
// This row has no TradingView side.
void history_tick_controls() {
    const std::vector<Bar> bars{high_second_bar, high_third_bar};
    Client enabled(history_config());
    Client disabled(PineStrategyConfig{});
    enabled.walk(bars);
    disabled.walk(bars);
    CHECK(enabled.last_error().empty());
    CHECK(disabled.last_error().empty());
    CHECK(enabled.reads.size() == 8);
    CHECK(disabled.reads.size() == 2);
    CHECK(enabled.history_tick_coverage().size() == 2);
    CHECK(disabled.history_tick_coverage().empty());
    for (std::size_t i = 0; i < enabled.reads.size(); ++i) {
        const auto& read = enabled.reads[i];
        const auto& bar = bars[i / 4];
        const bool high_first = bar.high - bar.open < bar.open - bar.low;
        const double points[]{bar.open, high_first ? bar.high : bar.low,
                              high_first ? bar.low : bar.high, bar.close};
        CHECK(read.index == static_cast<int>(i / 4));
        CHECK(read.quote == points[i % 4]);
    }
    auto disabled_config = PineStrategyConfig{};
    Client disabled_market(disabled_config);
    disabled_market.set_syminfo_session("24x7");
    disabled_market.set_syminfo_timezone("UTC");
    disabled_market.place = [](Client& host, int execution) {
        const char* ids[]{"open", "high", "low", "close"};
        if (execution <= 4) host.strategy_entry(ids[execution - 1], true);
        if (execution == 5) host.strategy_close_all();
    };
    disabled_market.walk({high_second_bar, high_third_bar, chart[2]}, "15", "15", false);
    CHECK(disabled_market.last_error().empty());
    CHECK(disabled_market.reads.size() == 3);
    CHECK(disabled_market.history_tick_coverage().empty());
    CHECK(disabled_market.fills.size() == 1);
    if (disabled_market.fills.size() == 1)
        CHECK(disabled_market.fills.front().interval_open_ms() == high_third_bar.timestamp);
}

// Pins current engine behavior on invented bars; not measured on TradingView.
// This row has no TradingView side.
void session_market_fill_point() {
    constexpr std::int64_t quarter = 15 * 60000;
    const char* const session = "1600-0200,0900-0945";
    const char* const zone = "America/Chicago";
    const auto night_open = kCmeOpen - kHourMs;
    // The first call starts the night leg; the second starts the final bar
    // before the break and supplies the next day-leg open for the close tick.
    market_fill_points(session, zone, "15",
                       {night_open, night_open + quarter, night_open + 2 * quarter},
                       kAtPlacementPoint);
    const auto last_night = night_open + 9 * kHourMs + 3 * quarter;
    const auto day_open = night_open + 17 * kHourMs;
    market_fill_points(session, zone, "15",
                       {last_night, day_open, day_open + quarter}, kAtPlacementPoint);
}

// Pins current engine behavior on invented bars; not measured on TradingView.
// This row has no TradingView side.
void same_bar_reentry() {
    const auto bar = high_second_bar;
    Client client(history_config());
    client.place = [](Client& host, int execution) {
        if (execution == 1) host.strategy_entry("reentry", true, na<double>(), na<double>(), 1);
        if (execution == 2) host.strategy_close("reentry");
        if (execution == 3) host.strategy_entry("reentry", true, na<double>(), na<double>(), 1);
    };
    client.walk({bar});
    CHECK(client.last_error().empty() && client.reads.size() == 4);
    CHECK(client.fills.size() == 3);
    if (client.fills.size() != 3) return;
    CHECK(client.fills[0].opened_units == 1
          && client.calculations_at_fill[0] == 1
          && client.fills[0].resolved_price == bar.open);
    CHECK(client.fills[1].closed_units == 1
          && client.calculations_at_fill[1] == 2
          && client.fills[1].resolved_price == bar.high);
    CHECK(client.fills[2].opened_units == 1
          && client.calculations_at_fill[2] == 3
          && client.fills[2].resolved_price == bar.low);
    CHECK(client.reads.back().size == 1 && client.reads.back().average == bar.low);
}

// Pins current engine behavior on invented bars; not measured on TradingView.
// This row has no TradingView side.
void intrabar_reversal() {
    const auto bar = high_second_bar;
    Client client(history_config());
    client.place = [](Client& host, int execution) {
        if (execution == 1) host.strategy_entry("long", true, na<double>(), na<double>(), 1);
        if (execution == 2) host.strategy_entry("turn", false, na<double>(), na<double>(), 1);
    };
    client.walk({bar});
    CHECK(client.last_error().empty());
    CHECK(client.reads.size() == 4);
    CHECK(client.fills.size() == 2);
    if (client.fills.size() != 2) return;
    CHECK(client.fills[0].opened_units == 1);
    CHECK(client.calculations_at_fill[0] == 1);
    CHECK(client.fills[0].resolved_price == bar.open);
    CHECK(client.fills[1].closed_units == 1);
    // expectation corrected: 1 -> -1, because opened units are signed.
    CHECK(client.fills[1].opened_units == -1);
    CHECK(client.calculations_at_fill[1] == 2);
    CHECK(client.fills[1].resolved_price == bar.high);
    CHECK(client.reads.back().size == -1 && client.reads.back().average == bar.high);
}

// Pins current engine behavior on invented bars; not measured on TradingView.
// This row has no TradingView side.
void limit_entries_on_history_ticks() {
    const auto first = high_second_bar;
    auto config = history_config();
    config.pyramiding = 4;
    config.initial_capital = 10000;
    Client client(config);
    client.set_syminfo_session("24x7");
    client.set_syminfo_timezone("UTC");
    client.place = [](Client& host, int execution) {
        if (execution == 1) host.strategy_entry("limit_open", true, 99, na<double>(), 1);
        if (execution == 2) host.strategy_entry("limit_high", true, 98, na<double>(), 1);
        if (execution == 3) host.strategy_entry("limit_low", true, 97, na<double>(), 1);
    };
    client.walk({first, high_third_bar});
    CHECK(client.last_error().empty() && client.reads.size() == 8);
    CHECK(client.fills.size() == 3);
    if (client.fills.size() != 3) return;
    const char* const ids[]{"limit_open", "limit_high", "limit_low"};
    for (std::size_t i = 0; i < client.fills.size(); ++i) {
        CHECK(client.fills[i].request().label == ids[i]
              && client.fills[i].interval_open_ms() == first.timestamp
              && client.fills[i].opened_units == 1);
    }
}

// Pins current engine behavior on invented bars; not measured on TradingView.
// This row has no TradingView side.
void declared_switch_market_fill_point() {
    for (const bool coof : {false, true}) {
        for (const bool pooc : {false, true}) {
            auto config = history_config();
            config.calc_on_order_fills = coof;
            config.process_orders_on_close = pooc;
            Client client(config);
            client.place = [](Client& host, int execution) {
                if (execution == 1)
                    host.strategy_entry("switch_market", true, na<double>(), na<double>(), 1);
            };
            client.walk({high_second_bar, high_third_bar});
            CHECK(client.last_error().empty() && client.fills.size() == 1);
            if (client.fills.size() != 1) continue;
            const auto& fill = client.fills.front();
            // Derived from version 5 rule 1; the earlier phase was not measured.
            CHECK(fill.interval_open_ms() == high_second_bar.timestamp
                  && fill.cursor.point.path_phase == NativePathPhase::Open
                  && client.calculations_at_fill.front() == 1
                  && fill.resolved_price == high_second_bar.open && fill.opened_units == 1);
        }
    }
}

void intraday_market_fill_point() {
    // Intraday market fills at the placement point, with the close order at the next open:
    // measured on TradingView with owned scripts (2026-12-01). The three UTC bars are invented.
    market_fill_points("24x7", "UTC", "15", {0, 900000, 1800000}, kAtPlacementPoint);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string row = argv[1];
    if (row == "projection") projected_timing();
    // Both ask at which price a calculation on the way of a bar values what is held.
    else if (row == "fill_mark") { fill_calculation_mark(); default_size_at_each_price(); }
    else if (row == "omitted_and_disabled") omitted_and_disabled();
    else if (row == "chart_transaction") chart_transaction_and_terminal_market();
    else if (row == "stop_next_crossing") stop_next_crossing();
    else if (row == "four_entries") four_entries();
    else if (row == "terminal_next_open") terminal_next_open();
    else if (row == "coof_pooc_count") coof_pooc_count();
    else if (row == "coverage_per_bar") coverage_per_bar();
    else if (row == "tail") tail_keeps_history();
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
    else if (row == "daily_slots") daily_slots_on_weekly_chart();
    else if (row == "supplied_labels") supplied_lower_labels();
    else if (row == "opening_rate") history_rate_at_chart_open();
    else if (row == "weekly_monthly_chart") weekly_monthly_chart();
    else if (row == "daily_chart_misaligned") daily_chart_misaligned();
    else if (row == "daily_market_fill_point") daily_market_fill_point();
    else if (row == "weekly_market_fill_point") weekly_market_fill_point();
    else if (row == "monthly_market_fill_point") monthly_market_fill_point();
    else if (row == "window_history") window_history();
    else if (row == "override_fallback_pooc_coof") override_walk_pooc_coof();
    else if (row == "calendar_fallback") calendar_walk();
    else if (row == "controls") history_tick_controls();
    else if (row == "session_market_fill_point") session_market_fill_point();
    else if (row == "same_bar_reentry") same_bar_reentry();
    else if (row == "intrabar_reversal") intrabar_reversal();
    else if (row == "limit_entries") limit_entries_on_history_ticks();
    else if (row == "declared_switch_market_fill_point") declared_switch_market_fill_point();
    else if (row == "intraday_market_fill_point") intraday_market_fill_point();
    else return 2;
    return failures != 0;
}
