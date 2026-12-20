#include <pineforge/order_money.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "native_margin_hooks_fixture.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using r4_test::test;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t quarter = 900000;

template<class A, class B>
bool comparable(const char* field, const A& actual, const B& expected) {
    if (actual != expected) {
        std::cerr << r4_test::scenario << ": NOT COMPARED: " << field << " '"
                  << actual << "' expected '" << expected << "'\n";
        ++r4_test::failures;
        return false;
    }
    return true;
}

template<class A, class B>
void require_equal(const char* field, const A& actual, const B& expected) {
    if (!comparable(field, actual, expected)) throw r4_test::Stop{};
}

void finished(const source::PineStrategyHost& host) {
    require_equal("run error", host.last_error(), std::string{});
}

Bar flat(std::int64_t time, double price, double volume = 1) {
    return {price, price, price, price, volume, time};
}

enum class Turn { Touch, Paired, Above, Limit, Leveraged };

struct Opening final : source::PineStrategyHost {
    Turn turn;
    std::array<double, 5> positions{};

    explicit Opening(Turn shape) : turn(shape) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 20204;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.margin_long = config.margin_short = turn == Turn::Leveraged ? 50 : 100;
        config.pyramiding = 1;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(4);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (turn == Turn::Leveraged) {
            if (i == 0) {
                strategy_entry("Long", true, missing, missing, 90);
                strategy_exit("Long Exit", "Long", 200, 25);
            } else if (i == 2) {
                strategy_entry("Short", false, missing, missing, 50);
                strategy_exit("Short Exit", "Short", 25, 200);
            }
        } else if (i == 0) {
            strategy_entry("Short", false);
            if (turn != Turn::Limit) {
                const double stop = turn == Turn::Touch ? 101 : turn == Turn::Above ? 102 : 200;
                strategy_exit("Short Exit", "Short", 50, stop);
            }
        } else if (i == 2) {
            if (turn == Turn::Limit) strategy_exit("Short Exit", "Short", 102, 200);
            strategy_entry("Long", true);
            if (turn == Turn::Paired) strategy_close("Short");
            strategy_exit("Long Exit", "Long", 200, 50);
        }
        positions.at(static_cast<std::size_t>(i)) = signed_position_size();
    }
};

void opening_turn(Turn shape) {
    constexpr std::int64_t start = 946684800000;
    constexpr auto turn_time = start + 3 * quarter;
    const bool leveraged = shape == Turn::Leveraged;
    std::array<Bar, 5> bars{};
    for (int i = 0; i < 5; ++i)
        bars[i] = flat(start + i * quarter, i < 3 ? 100 : leveraged ? 87 : 101);
    Opening host(shape);
    host.run(bars.data(), 5, "15", "15");
    finished(host);
    require_equal("position before the turn", host.positions[2], leveraged ? 90.0 : -50.0);
    if (leveraged) {
        CHECK(host.positions[3] == -50);
        CHECK(host.positions[4] == -50);
        return;
    }
    require_equal("closed trades", host.trade_count(), 2);
    if (shape == Turn::Limit) return;

    // Rules 2 and 13: the turn trades before the account looks at the open.
    const auto first = host.get_trade(0);
    CHECK(!first.is_long);
    CHECK(first.qty == 50);
    CHECK(first.entry_price == 100);
    CHECK(first.exit_time == turn_time);
    CHECK(first.exit_price == 101);
    CHECK(first.exit_comment != "Margin call");
    const auto second = host.get_trade(1);
    CHECK(second.is_long);
    CHECK(second.entry_id == "Long");
    CHECK(second.exit_comment == "Margin call");
    CHECK(second.qty == 1);
    CHECK(second.entry_time == turn_time);
    CHECK(second.exit_time == turn_time);
    CHECK(second.entry_price == 101);
    CHECK(second.exit_price == 101);
    CHECK(host.positions[3] == 49);
    CHECK(host.positions[4] == 49);
}

constexpr std::int64_t day = 86400000;
constexpr double micro = .000001;

struct LongBook final : source::PineStrategyHost {
    double quantity;
    int close_bar = 2;
    double equity = missing;
    double held = missing;

    LongBook(double capital, double tick, double units, double fee = 0, double share = 100,
             double step = micro, int lots = 1) : quantity(units) {
        attach_pine_execution_adapter();
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", step);
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = share;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = fee;
        config.margin_long = config.margin_short = 100;
        config.pyramiding = lots;
        config.slippage = 0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("L", true, missing, missing, quantity);
        if (i == 1) {
            held = physical_position().signed_units;
            equity = current_equity() + open_profit(position_avg_price());
        }
        if (i == close_bar) strategy_close_all();
    }

    void measure(const std::vector<Bar>& bars) {
        run(bars.data(), static_cast<int>(bars.size()));
        finished(*this);
        require_equal("open long on the entry bar", held > 0, true);
    }

    void check_equity(double expected) const {
        CHECK(std::abs(equity - expected) < 1e-9);
    }
};

void before_small_deficit() {
    LongBook book(9999.9000055, .1, 99999.000048);
    book.close_bar = 3;
    book.measure({flat(day, .11), flat(2 * day, .11), {.21, 2.01, .21, .21, 1, 3 * day},
                  flat(4 * day, .21), flat(5 * day, .21)});
    book.check_equity(9999.9000055);
}

void after_opening_call(double price) {
    LongBook book(10000.00003, 1, 99.95, .1);
    book.measure({flat(day, price), flat(2 * day, price), flat(3 * day, price), flat(4 * day, price)});
    book.check_equity(9989.9850504);
}

void before_later_call() {
    LongBook book(10009.8999101, .1, missing, .1);
    book.measure({flat(day, .11), flat(2 * day, .11), {2.01, 3.01, .91, 1.01, 1, 3 * day},
                  flat(4 * day, 1.01)});
    book.check_equity(9999.90001009);
}

void covered_entry(bool use_default) {
    LongBook book(use_default ? 10000 : 10000.000004, 1, use_default ? missing : 90.000003, .1, 95);
    book.measure({flat(day, 100.01), {100.01, 101.01, 99.01, 100.01, 1, 2 * day},
                  {100.01, 102.01, 98.01, 100.01, 1, 3 * day}, flat(4 * day, 100.01)});
    book.check_equity(use_default ? 9990.5094906 : 9991.0000037);
}

double requirement(double units, double mark, double step, double tick, int lots) {
    LongBook book(units + 100, tick, units, 0, 100, step, lots);
    book.measure({flat(day, 1), flat(2 * day, 1)});
    const auto count = std::llround(book.held / step);
    require_equal("steps at the fill", count, std::llround(units / step));
    const order_machine::Terms terms{units + 100, 1, 1, 1};
    return order_action::money_round(terms.required(count, step, mark, 1));
}

void equal_requirements() {
    const double tenths = requirement(100000000015, .1, .1, .1, 1);
    const double halves = requirement(10000000001.5, 1, .5, 1, 2);
    CHECK(tenths == 10000000002);
    CHECK(halves == tenths);
}

void after_one_unit() {
    // Rule 21: the look belongs to the cut, before its result posts.
    using namespace order_machine;
    Account account({.5, 1}, {89999999993.75, 1, 1, 1});
    constexpr Steps held = 200000000000;
    account.booked({1, held, 1, true, 1, held, {}}, 0);
    const auto next = account.booked({1, 2, 1, false, 2, 2, {{1, 2}}}, 0);
    CHECK(next.steps == 80000000040);
}

constexpr std::int64_t start_time = 1744934400000;
constexpr std::int64_t stop_time = 1774034100000;
enum class Schedule { Named, Short, Slipped, Stop, TwoStops };

struct Scheduled final : source::PineStrategyHost {
    Schedule schedule;

    explicit Scheduled(Schedule which) : schedule(which) {
        attach_pine_execution_adapter();
        const bool stops = schedule == Schedule::Stop || schedule == Schedule::TwoStops;
        const bool slipped = schedule == Schedule::Slipped;
        const bool named = schedule == Schedule::Named;
        source::PineStrategyConfig config;
        config.initial_capital = stops ? 5894.868194999993 : slipped ? 302.618
                                      : named ? 10000.0000055 : 1000;
        config.pyramiding = 1;
        config.margin_long = config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = stops ? .04 : 0;
        config.slippage = stops ? 1 : slipped ? 10 : 0;
        config.process_orders_on_close = slipped;
        configure_pine_strategy(config);
        set_syminfo_mintick(stops ? .01 : slipped ? .00001 : 1);
        set_syminfo_metadata("qty_step", named ? micro : slipped ? .01 : 1);
        if (stops) {
            set_syminfo_timezone("America/New_York");
            set_syminfo_session("0930-1600:23456");
        }
    }

    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        if (schedule == Schedule::Named) {
            if (time == start_time) strategy_entry("Long", true, missing, missing, 10000.000003);
            if (time == start_time + 2 * quarter) strategy_close("Long");
        } else if (schedule == Schedule::Short) {
            if (time == start_time) strategy_entry("Short", false, missing, missing, 10);
            if (time == start_time + 2 * quarter) strategy_close_all();
        } else if (schedule == Schedule::Slipped) {
            if (time == start_time) strategy_entry("S", false, missing, missing, 275);
            if (time == start_time + 3 * quarter) strategy_close_all();
        } else {
            if (time == stop_time) strategy_entry("Short", false, missing, missing, 516);
            if (time == stop_time + quarter && signed_position_size() != 0) {
                strategy_exit("SE", "Short", missing, 11.49014940701492);
                if (schedule == Schedule::TwoStops) strategy_entry("L", true, missing, 12.5, 10);
            }
            if (time == stop_time + 3 * quarter) strategy_close_all();
        }
    }
};

void short_reports() {
    const auto t = start_time;
    const Bar bars[] = {flat(t, 100, 100), flat(t + quarter, 100, 100),
                        {100, 110, 100, 110, 100, t + 2 * quarter},
                        flat(t + 3 * quarter, 110, 100), flat(t + 4 * quarter, 110, 100)};
    Scheduled batch(Schedule::Short);
    batch.run(bars, 5, "15", "15");
    finished(batch);
    require_equal("report trades", batch.report_trade_count(), 2);
    require_equal("closed trades", batch.trade_count(), 2);
    for (int i = 0; i < 2; ++i) {
        const auto row = batch.get_report_trade(i);
        CHECK(!row.is_long);
        CHECK(row.entry_id == "Short");
        CHECK(row.entry_bar_index == 1);
        CHECK(row.exit_bar_index == 2 + i);
        CHECK(row.entry_time == t + quarter);
        CHECK(row.exit_time == t + (2 + i) * quarter);
        CHECK(row.entry_price == 100);
        CHECK(row.exit_price == 110);
        CHECK(row.qty == (i == 0 ? 4 : 6));
        CHECK(row.pnl == (i == 0 ? -40 : -60));
        CHECK(row.commission == 0);
        // A margin call has the same exit id as a close of the whole position.
        CHECK(row.exit_id == "Close position order");
    }
    CHECK(batch.get_report_trade(0).exit_comment == "Margin call");

    Scheduled stream(Schedule::Short);
    require_equal("begin stream", stream.stream_begin(bars, 1, "15", "15"), true);
    require_equal("live stream", stream.stream_is_realtime(), true);
    for (int i = 1; i < 5; ++i)
        require_equal("next bar", stream.stream_push_bar(bars[i]), true);
    finished(stream);
    require_equal("forward closed trades", stream.trade_count(), batch.trade_count());
    const auto same = [](double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; };
    for (int i = 0; i < batch.trade_count(); ++i) {
        const auto a = batch.get_trade(i);
        const auto b = stream.get_trade(i);
        CHECK(a.entry_time == b.entry_time);
        CHECK(a.exit_time == b.exit_time);
        CHECK(a.entry_bar_index == b.entry_bar_index);
        CHECK(a.exit_bar_index == b.exit_bar_index);
        CHECK(a.is_long == b.is_long);
        CHECK(a.entry_id == b.entry_id);
        CHECK(a.exit_id == b.exit_id);
        CHECK(a.entry_comment == b.entry_comment);
        CHECK(a.exit_comment == b.exit_comment);
        CHECK(same(a.entry_price, b.entry_price));
        CHECK(same(a.exit_price, b.exit_price));
        CHECK(same(a.qty, b.qty));
        CHECK(same(a.pnl, b.pnl));
        CHECK(same(a.pnl_pct, b.pnl_pct));
        CHECK(same(a.commission, b.commission));
    }
    require_equal("end stream", stream.stream_end(), true);
    finished(stream);
}

void named_close() {
    const auto t = start_time;
    const Bar bars[] = {flat(t, 1, 100), flat(t + quarter, 1, 100),
                        {1, 3, 1, 2, 100, t + 2 * quarter},
                        flat(t + 3 * quarter, 2, 100), flat(t + 4 * quarter, 2, 100)};
    Scheduled host(Schedule::Named);
    host.run(bars, 5, "15", "15");
    finished(host);
    require_equal("closed trades", host.trade_count(), 2);
    const auto sale = host.get_trade(0);
    CHECK(sale.exit_comment == "Margin call");
    CHECK(sale.exit_time == t + 2 * quarter);
    CHECK(sale.qty == 1);
    CHECK(sale.exit_price == 2);
    const auto close = host.get_trade(1);
    CHECK(close.exit_time == t + 3 * quarter);
    CHECK(close.exit_price == 2);
    CHECK(std::abs(close.qty - 9999.000003) < 1e-9);
    CHECK(host.live_position_size() == -1);
}

void slipped_short() {
    const auto t = start_time;
    const Bar bars[] = {flat(t, 1.1, 100), {1.1, 1.1002, 1.0999, 1.10019, 100, t + quarter},
                        flat(t + 2 * quarter, 1.10019, 100), flat(t + 3 * quarter, 1.10019, 100),
                        flat(t + 4 * quarter, 1.10019, 100)};
    Scheduled host(Schedule::Slipped);
    host.run(bars, 5, "15", "15");
    finished(host);
    require_equal("at least two trades", host.trade_count() >= 2, true);
    const auto first = host.get_trade(0);
    CHECK(first.exit_time == t + quarter);
    CHECK(std::llround(first.exit_price / .00001) == 110029);
    CHECK(std::llround(first.qty / .01) == 4);
    const auto last = host.get_trade(host.trade_count() - 1);
    CHECK(last.exit_time == t + 3 * quarter);
    CHECK(std::llround(last.exit_price / .00001) == 110029);
}

void stop_crossing(bool extra) {
    const auto t = stop_time;
    const Bar bars[] = {flat(t, 11.41, 100), {11.41, 11.43, 11.41, 11.42, 100, t + quarter},
                        {11.42, 11.52, extra ? 11.40 : 11.30, 11.42, 100, t + 2 * quarter},
                        flat(t + 3 * quarter, 11.42, 100)};
    Scheduled host(extra ? Schedule::TwoStops : Schedule::Stop);
    host.run(bars, 4, "15", "15");
    finished(host);
    require_equal("closed trades", host.trade_count(), 2);
    const auto first = host.get_trade(0);
    CHECK(first.exit_time == t + quarter);
    CHECK(first.qty == 1);
    CHECK(std::llround(first.exit_price / .01) == 1142);
    const auto second = host.get_trade(1);
    CHECK(second.exit_time == t + 2 * quarter);
    CHECK(second.qty == 515);
    CHECK(std::llround(second.exit_price / .01) == 1151);
}
namespace margin_cases {
using l4b_fixture::liquidations;
using l4b_fixture::margin_spec;
using r4_test::Host;
using r4_test::near;
namespace orders = pineforge::native_order;

NativeRunSpec settings(double maintenance, bool fourfold = false) {
    auto spec = margin_spec("margin");
    NativeMarginModel model;
    model.initial_long = model.initial_short = .5;
    model.maintenance_long = model.maintenance_short = maintenance;
    if (fourfold) model.shortfall_multiple = 4;
    spec.margin = model;
    return spec;
}

enum class Policy { Observe, Reprice };

struct Observer final : Host {
    explicit Observer(Policy input = Policy::Observe) : policy(input) {}
    Policy policy;
    std::vector<orders::MarginCallEvent> notices;
    std::vector<std::optional<double>> levels;

    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        levels.push_back(native_liquidation_price());
    }
    void on_margin_call(const orders::MarginCallEvent& event) override {
        notices.push_back(event);
    }
    orders::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        if (policy != Policy::Reprice) return Host::resolve_execution_terms(facts);
        double price = facts.default_resolved_price;
        if (facts.definition && facts.definition->origin == orders::RequestOrigin::KernelLiquidation)
            price = std::floor(price / .01 + .5) * .01 - 5 * .01;
        return {price, std::nullopt, orders::OpeningShape::Transact};
    }
};

void drive(Host& host, const NativeRunSpec& spec, double units = 20) {
    host.calculation = [units](Host& h) {
        if (h.calculations == 1) r4_test::put(h, r4_test::tx(units, "entry"));
    };
    const Bar bars[] = {l4b_fixture::ohlc(0, 100, 100, 100, 100),
                        l4b_fixture::ohlc(1, 100, 101, 95, 96)};
    require_equal("configuration applied", host.configure_native(spec).status == NativeSetupStatus::Applied, true);
    host.run(bars, 2);
    require_equal("run error", host.last_error(), std::string{});
    require_equal("completed", host.native_state().kind == NativeLifecycleKind::Completed, true);
    require_equal("calculations", host.calculations, 2);
}

void passive_report() {
    auto spec = settings(.5, true);
    Host plain;
    Observer passive;
    drive(plain, spec);
    drive(passive, spec);
    require_equal("passive sales", liquidations(passive).size(), 1U);
    require_equal("default trades", plain.rows().size(), 1U);
    require_equal("passive trades", passive.rows().size(), plain.rows().size());
    const auto& a = plain.rows()[0];
    const auto& b = passive.rows()[0];
    CHECK(a.entry_time == b.entry_time);
    CHECK(a.exit_time == b.exit_time);
    CHECK(a.entry_price == b.entry_price);
    CHECK(a.exit_price == b.exit_price);
    CHECK(a.qty == b.qty);
    CHECK(a.pnl == b.pnl);
    CHECK(a.is_long == b.is_long);
    CHECK(a.entry_id == b.entry_id);
    CHECK(a.exit_id == b.exit_id);
    CHECK(a.exit_comment == b.exit_comment);
}

void fees() {
    auto spec = settings(.48, true);
    spec.fee_kind = NativeFeeKind::CashPerUnit;
    spec.fee_value = .5;
    spec.margin->initial_long = spec.margin->initial_short = .4;
    Observer host;
    drive(host, spec);
    const auto rows = liquidations(host);
    require_equal("sales", rows.size(), 1U);
    near(rows.front().resolved_price, 95);
    require_equal("notices", host.notices.size(), 1U);
    // expectation corrected: 890 - .5 * sold -> 890, because the notice holds the equity at the
    // look that found the call, before the sale and its fee.
    near(host.notices.front().equity, 890);
}

void quiet_level() {
    auto spec = settings(.5);
    spec.initial_capital = 900;
    spec.fee_value = 10;
    Observer host;
    drive(host, spec, 10);
    CHECK(liquidations(host).empty());
    require_equal("opening levels", host.levels.size(), 2U);
    CHECK(!host.levels[0]);
    require_equal("level on the long", host.levels[1].has_value(), true);
    near(*host.levels[1], 22);
}

void repriced_sale() {
    const auto spec = settings(.5, true);
    Observer control;
    drive(control, spec);
    const auto sales = liquidations(control);
    require_equal("control sales", sales.size(), 1U);
    require_equal("notices", control.notices.size(), 1U);
    near(control.notices.front().fill_price, 95);
    Observer changed(Policy::Reprice);
    drive(changed, spec);
    const auto repriced = liquidations(changed);
    require_equal("repriced sales", repriced.size(), 1U);
    // expectation corrected: 94.95 -> 95, because the host's execution terms are no longer asked for a
    // margin call: the call's fill keeps the control's price (the run's own slippage still applies).
    near(repriced.front().resolved_price, 95);
    near(repriced.front().closed_units, sales.front().closed_units);
}

void full_requirement() {
    Observer host;
    drive(host, settings(1));
    require_equal("sale before level observation", !liquidations(host).empty(), true);
    CHECK(!host.native_liquidation_price());
}
}  // namespace margin_cases

enum class Path { Held, Guard, Explicit, Cancel, Market, Close, Plain, Limit };

struct Reversal {
    const char* name;
    Path path;
    bool buy;
    int percent;
    double stop;
    double guard;
    double own;
    double result;

    bool large() const { return stop > 30; }
    double mark() const { return stop + (buy ? -6 : 6); }
    double capital() const { return large() ? 149999999960.0 : 360; }
    bool protective() const {
        return path != Path::Close && path != Path::Plain && path != Path::Limit;
    }
    std::array<Bar, 7> bars() const {
        std::array<Bar, 7> series{};
        constexpr std::int64_t first = 1800000000000;
        const double last = path == Path::Cancel || path == Path::Market ? guard : stop;
        for (int i = 0; i < 7; ++i)
            series[i] = flat(first + i * 60000, i < 4 ? mark() : last, 100);
        const double open = large() && path == Path::Guard ? mark() - 1 : mark();
        series[4] = {open, buy ? last + 1 : open + 1, buy ? open - 1 : last - 1,
                     last, 100, series[4].timestamp};
        if (path == Path::Cancel) series[6] = {last, last, stop - 1, stop, 100, series[6].timestamp};
        return series;
    }
};

struct Snapshot {
    int count = 0;
    int side = -1;
    bool buy = false;
    double stop = missing;
};

struct Execution {
    std::string name;
    std::int64_t bar;
    double price;
    double closed;
    double opened;
};

struct Reversing final : source::PineStrategyHost {
    const Reversal& row;
    Snapshot sent, resting, at_exit, before_cancel, after_cancel;
    double at_order = missing, before_path = missing, after_exit = missing, last = missing;
    int errors = 0;
    std::vector<Execution> fills;

    explicit Reversing(const Reversal& input) : row(input) {
        source::PineStrategyConfig config;
        config.initial_capital = row.capital();
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = row.percent;
        config.margin_long = config.margin_short = 100;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    Snapshot pending() {
        Snapshot out;
        for (int i = 0; i < pending_order_count(); ++i) {
            pf_pending_order_v1_t order{};
            if (observe_pending_copy_v1(i, &order) != 0) {
                ++errors;
                continue;
            }
            if (std::strcmp(order.id, "Flip") != 0) continue;
            ++out.count;
            out.side = order.created_position_side;
            out.buy = order.is_long != 0;
            out.stop = order.stop_price;
        }
        return out;
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("Base", !row.buy, missing, missing, 3);
        if (i == 1 && row.protective()) strategy_exit("Guard", "Base", missing, row.guard);
        if (i == 2 && row.path != Path::Market) {
            at_order = live_position_size();
            strategy_entry("Flip", row.buy, missing, row.stop, row.path == Path::Explicit ? 20 : missing);
            sent = pending();
        }
        if (i == 3) {
            before_path = live_position_size();
            if (row.path != Path::Market) resting = pending();
            if (row.path == Path::Close) strategy_close("Base");
            if (row.path == Path::Plain) strategy_order("Guard", false, 3, missing, row.guard);
            if (row.path == Path::Limit) strategy_exit("Guard", "Base", row.guard, 16);
        }
        if (i == 4 && row.path == Path::Market) {
            at_order = live_position_size();
            strategy_entry("Flip", false);
            sent = pending();
        }
        if (i == 5 && row.path == Path::Cancel) {
            before_cancel = pending();
            strategy_cancel("Flip");
            after_cancel = pending();
        }
        if (i == 6) last = live_position_size();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back({event.request().label, event.interval_index(), event.resolved_price,
                         event.closed_units, event.opened_units});
        if (fills.size() == 2 && row.path != Path::Held) {
            after_exit = live_position_size();
            if (row.path != Path::Market) at_exit = pending();
        }
    }
};

void check_order(const Reversal& row, const Snapshot& order, const char* moment, bool working) {
    const bool market = row.path == Path::Market;
    if (!comparable(moment, order.count, 1)) return;
    const int before = r4_test::failures;
    CHECK(order.buy == row.buy);
    if (!market) CHECK(order.stop == row.stop);
    if (working) CHECK(order.side == static_cast<int>(row.buy ? PositionSide::SHORT : PositionSide::LONG));
    if (r4_test::failures != before) {
        std::printf("order fields: moment=%s scenario=%s buy=%d stop=%.17g side=%d\n",
                    moment, row.name, order.buy, order.stop, order.side);
    }
}

void reversal(const Reversal& row) {
    Reversing host(row);
    const auto bars = row.bars();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    finished(host);
    require_equal("pending copy errors", host.errors, 0);
    require_equal("opening fill present", !host.fills.empty(), true);
    const double seed = row.buy ? -3 : 3;
    const bool market = row.path == Path::Market;
    const auto& first = host.fills.front();
    CHECK(first.name == "Base");
    CHECK(first.bar == 1);
    CHECK(first.price == row.mark());
    CHECK(first.closed == 0);
    CHECK(first.opened == seed);
    CHECK(host.before_path == seed);
    CHECK(host.at_order == (market ? 0 : seed));
    check_order(row, host.sent, "reversals at submission", false);
    if (!market) check_order(row, host.resting, "reversals before the path", true);
    if (row.path != Path::Held) {
        require_equal("prior close present", host.fills.size() >= 2, true);
        const auto& close = host.fills[1];
        if (row.path != Path::Close) CHECK(close.name == "Guard");
        CHECK(close.bar == 4);
        CHECK(close.price == row.guard);
        CHECK(close.closed == 3);
        CHECK(close.opened == 0);
        CHECK(host.after_exit == 0);
        if (!market) check_order(row, host.at_exit, "reversals at the exit", true);
    }
    if (row.path == Path::Cancel) {
        check_order(row, host.before_cancel, "reversals before cancellation", true);
        CHECK(host.after_cancel.count == 0);
        CHECK(host.fills.size() == 2);
        CHECK(host.last == 0);
    } else if (std::isfinite(row.result)) {
        const bool held = row.path == Path::Held;
        require_equal("fill count", host.fills.size(), held ? 2U : 3U);
        const auto& flip = host.fills.back();
        CHECK(flip.name == "Flip");
        CHECK(flip.bar == (market ? 5 : 4));
        CHECK(flip.price == (market ? 21 : row.stop));
        CHECK(flip.closed == (held ? 3 : 0));
        CHECK(flip.opened == row.result);
        CHECK(host.last == row.result);
    }
}

void submitted_flip(const Reversal& row) {
    const bool market = row.path == Path::Market;
    Reversing host(row);
    const auto bars = row.bars();
    // Stop at the calculation that sent Flip, before its next working point.
    host.run(bars.data(), market ? 5 : 3, "1", "1");
    finished(host);
    require_equal("pending copy errors", host.errors, 0);
    require_equal("position at Flip", host.at_order, market ? 0.0 : 3.0);
    require_equal("Flip rows at submission", host.sent.count, 1);
}
}  // namespace

int main() {
    test("short stop at the open", [] { opening_turn(Turn::Touch); });
    test("close after the buy", [] { opening_turn(Turn::Paired); });
    test("short stop above the open", [] { opening_turn(Turn::Above); });
    test("reachable short limit", [] { opening_turn(Turn::Limit); });
    test("leveraged long turns short", [] { opening_turn(Turn::Leveraged); });
    test("equity before a small deficit", before_small_deficit);
    test("fees at the opening print", [] { after_opening_call(100); });
    test("fees between ticks", [] { after_opening_call(100.01); });
    test("commission before a later call", before_later_call);
    test("covered default entry", [] { covered_entry(true); });
    test("covered explicit entry", [] { covered_entry(false); });
    test("just below ten billion", [] {
        CHECK(requirement(9999999999.5, 1, .5, 1, 2) == 10000000000);
    });
    test("quarter steps at twice the entry", [] {
        CHECK(requirement(5000000000.5, 2, .25, 1, 1) == 10000000001);
    });
    test("unit above ten billion", [] {
        CHECK(requirement(10000000001, 1, .5, 1, 2) == 10000000001);
    });
    test("half above ten billion", [] {
        CHECK(requirement(10000000000.5, 1, .5, 1, 2) == 10000000001);
    });
    test("tenths below the half", [] {
        CHECK(requirement(100000000094, .1, .1, .1, 1) == 10000000009);
    });
    test("tenths on a unit", [] {
        CHECK(requirement(100000000010, .1, .1, .1, 1) == 10000000001);
    });
    test("tenths on a half", [] {
        CHECK(requirement(100000000005, .1, .1, .1, 1) == 10000000001);
    });
    test("same requirement on two grids", equal_requirements);
    test("fractional entry at a distant mark", [] {
        CHECK(requirement(100000.00006, 100000, micro, 1, 1) == 10000000006);
    });
    test("follow up after one unit", after_one_unit);
    test("named close keeps its size", named_close);
    test("short reports in batch and forward", short_reports);
    test("slipped short at the close", slipped_short);
    test("high first with a stop", [] { stop_crossing(false); });
    test("stop beside another entry", [] { stop_crossing(true); });
    test("passive margin report", margin_cases::passive_report);
    test("marked equity after opening fees", margin_cases::fees);
    test("level from marked equity", margin_cases::quiet_level);
    test("price changes after sizing", margin_cases::repriced_sale);
    test("full maintenance at the low", margin_cases::full_requirement);
    const Reversal rows[] = {
        {"held sell", Path::Held, false, 100, 18, 16, 20, 0},
        {"held large buy", Path::Held, true, 100, 25000000000, 25000000002, missing, missing},
        {"funded sell", Path::Guard, false, 50, 18, 21, 10, -13},
        {"funded buy", Path::Guard, true, 50, 30, 27, 6, 9},
        {"explicit sell", Path::Explicit, false, 100, 18, 21, 20, -3},
        {"cancelled sell", Path::Cancel, false, 100, 18, 21, 20, 0},
        {"market sell", Path::Market, false, 50, 18, 21, 8, -8},
        {"declined sell", Path::Guard, false, 100, 18, 21, 20, -3},
        {"large buy after guard", Path::Guard, true, 100, 25000000000, 24999999997, missing, missing},
        {"after market close", Path::Close, false, 100, 18, 24, 20, missing},
        {"after plain stop", Path::Plain, false, 100, 18, 21, 20, missing},
        {"after limit", Path::Limit, false, 100, 18, 25, 20, missing},
    };
    for (const auto& row : rows) test(row.name, [&] { reversal(row); });
    test("Flip at the stop call", [] {
        submitted_flip({"held sell", Path::Held, false, 100, 18, 16, 20, 0});
    });
    test("Flip at the market call", [] {
        submitted_flip({"market sell", Path::Market, false, 50, 18, 21, 8, -8});
    });
    return r4_test::failures ? 1 : 0;
}
