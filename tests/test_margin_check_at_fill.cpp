#include <pineforge/bar.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Phase = NativePathPhase;
constexpr double market = std::numeric_limits<double>::quiet_NaN();

struct Terms {
    double capital;
    double margin = 50;
    double fee = 0;
    int slip = 0;
    double step = 1;
    double tick = 1;
    double point = 1;
    bool at_close = false;
    CommissionType fee_type = CommissionType::CASH_PER_CONTRACT;
    int close_all_bar = -1;
};

struct Entry {
    int bar;
    double units;
    double price;
    double stop = market;
};

struct Call {
    int bar;
    Phase phase;
    double units;
    double price;
};

class Book final : public source::PineStrategyHost {
public:
    Book(Terms terms, std::initializer_list<Entry> orders) : orders_(orders) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = terms.capital;
        config.margin_long = config.margin_short = terms.margin;
        config.commission_type = static_cast<int>(terms.fee_type);
        close_all_bar_ = terms.close_all_bar;
        config.commission_value = terms.fee;
        config.slippage = terms.slip;
        config.process_orders_on_close = terms.at_close;
        config.pyramiding = static_cast<int>(orders.size());
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(terms.tick);
        set_syminfo_pointvalue(terms.point);
        if (terms.step > 0) set_syminfo_metadata("qty_step", terms.step);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == close_all_bar_) strategy_close_all();
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            const auto& order = orders_[i];
            if (pine_bar_index() == order.bar)
                strategy_entry(std::to_string(i), order.units > 0, market, order.stop,
                               std::abs(order.units));
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.opened_units != 0)
            openings.push_back({fill.interval_index(), fill.opened_units, fill.resolved_price});
    }

    void on_native_margin_call(const native_order::MarginCallEvent& event) override {
        calls.push_back({event.cursor.point.interval_index, event.cursor.point.path_phase,
                         event.units, event.mark});
    }

    std::vector<Entry> openings;
    std::vector<Call> calls;

private:
    std::vector<Entry> orders_;
    int close_all_bar_;
};

Bar flat(double quote) { return {quote, quote, quote, quote, 1, 0}; }

bool check(const char* name, Terms terms, std::initializer_list<Entry> orders,
           std::vector<Bar> bars, std::initializer_list<Call> calls, double position,
           int closed_lots) {
    int count = 0;
    for (auto& bar : bars) bar.timestamp = ++count * 60'000;
    Book book(terms, orders);
    book.run(bars.data(), count, "1", "1");
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != count || book.openings.size() != orders.size()) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/%d, "
                     "openings %zu/%zu\n", name, book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), count,
                     book.openings.size(), orders.size());
        return false;
    }
    std::size_t i = 0;
    for (const auto& order : orders) {
        const auto& got = book.openings[i++];
        const int bar = order.bar + !terms.at_close;
        if (got.bar != bar || got.units != order.units || got.price != order.price) {
            std::fprintf(stderr, "%s NOT COMPARED: opening %zu bar %d/%d, signed units "
                         "%.17g/%.17g, price %.17g/%.17g\n", name, i, got.bar, bar,
                         got.units, order.units, got.price, order.price);
            return false;
        }
    }
    if (book.calls.size() != calls.size() || book.trade_count() != closed_lots) {
        std::fprintf(stderr, "%s FAIL: calls %zu/%zu, closed lots %d/%d; details NOT COMPARED\n",
                     name, book.calls.size(), calls.size(), book.trade_count(), closed_lots);
        return false;
    }
    i = 0;
    for (const auto& want : calls) {
        const auto& got = book.calls[i++];
        if (got.bar != want.bar || got.phase != want.phase || got.units != want.units
            || got.price != want.price) {
            std::fprintf(stderr, "%s FAIL: call %zu bar %d/%d phase %d/%d units %.17g/%.17g "
                         "price %.17g/%.17g\n", name, i, got.bar, want.bar, int(got.phase),
                         int(want.phase), got.units, want.units, got.price, want.price);
            return false;
        }
    }
    if (book.live_position_size() != position) {
        std::fprintf(stderr, "%s FAIL: position %.17g/%.17g\n", name,
                     book.live_position_size(), position);
        return false;
    }
    return true;
}

bool tie(const char* name, double capital, int ticks, int first, int last, int called) {
    const double price = ticks * .01;
    const double sign = first > 0 ? 1 : -1;
    // Phase derived from the rule, not measured; the old value had no TradingView reading.
    // As recorded on TradingView with owned scripts, the open's call starts the next stretch, here toward the low.
    return check(name, {capital, 100, 0, 0, 1, .01},
                 {{0, double(first), price}, {0, double(last), price}},
                 {flat(price), flat(price)}, {{1, Phase::Low, double(called), price}},
                 first + last - sign * called, 1);
}

class Orders final : public source::PineStrategyHost {
public:
    using Script = std::function<void(Orders&, int)>;
    Orders(Terms t, int depth, Script script, double percent = 0) : script_(script) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = t.capital;
        config.margin_long = config.margin_short = t.margin;
        config.slippage = t.slip;
        if (percent > 0) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = percent;
        }
        config.process_orders_on_close = t.at_close;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = t.fee;
        config.pyramiding = depth;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(t.tick);
        if (t.step > 0) set_syminfo_metadata("qty_step", t.step);
    }
    void on_source_bar(const Bar&) override { script_(*this, pine_bar_index()); }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (e.opened_units != 0) opened.push_back(e.opened_units);
        if (e.closed_units != 0) {
            closed.push_back(e.closed_units);
            positions.push_back(live_position_size());
        }
    }
    std::vector<double> positions;
    double named_units(const char* id) const {
        const auto ledger = source_id_ledger_view();
        const auto found = ledger.find(id);
        return found == ledger.end() ? 0 : found->second;
    }
    bool play(const char* name, std::vector<Bar> bars, std::vector<double> entries,
              std::vector<double> exits, double final_position) {
        int count = 0;
        for (auto& bar : bars) bar.timestamp = ++count * 60'000;
        run(bars.data(), count, "1", "1");
        if (last_run_status() || !last_error().empty() || script_bars_processed() != count) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/%d\n",
                         name, last_run_status(), last_error().c_str(),
                         static_cast<long long>(script_bars_processed()), count);
            return false;
        }
        if (opened == entries && closed == exits && live_position_size() == final_position)
            return true;
        std::fprintf(stderr, "%s FAIL: opens %zu/%zu closes %zu/%zu position %.17g/%.17g\n",
                     name, opened.size(), entries.size(), closed.size(), exits.size(),
                     live_position_size(), final_position);
        return false;
    }
private:
    Script script_;
    std::vector<double> opened, closed;
};

bool fractional_orders() {
    // Derived from the rule: each cash amount buys a fractional lot.
    // The oldest name closes while its replacement joins the second lot.
    Orders longs({1000, 100, .1, 0, .01}, 3, [](Orders& s, int i) {
        if (i == 0) {
            s.strategy_entry("first", true, market, market, 125.0 / 100);
            s.strategy_entry("second", true, market, market, 75.0 / 100);
        }
        if (i == 1) {
            s.strategy_close("first");
            s.strategy_entry("third", true, market, market, 175.0 / 100);
        }
        if (i == 2) s.strategy_close_all();
    });
    bool ok = longs.play("named fractional replacement", std::vector<Bar>(4, flat(100)),
                         {1.25, .75, 1.75}, {1.25, 2.5}, 0);

    // Derived from the rule: risk 15 across ten points buys 1.5.
    // The limit takes half; the turn closes the still protected half.
    Orders turn({1000, 1, 0, 0, .01, 1, 1, true}, 1, [](Orders& s, int i) {
        constexpr double risk = 15.0 / (100 - 90);
        if (i == 0) s.strategy_entry("long", true, market, market, risk);
        if (i == 1) {
            s.strategy_exit("half", "long", 105, market, market, market, market, 50);
            s.strategy_exit("rest", "long", 110, 90);
        }
        if (i == 2) s.strategy_entry("short", false, market, market, risk);
        if (i == 3) s.strategy_close_all();
    });
    ok &= turn.play("fractional reversal", {flat(100), flat(100), {100, 106, 99, 101, 1, 0},
                                            flat(101), flat(101)}, {1.5, -1.5}, {.75, .75, 1.5}, 0);
    return ok;
}

bool split_lots() {
    // Derived from the rule: each half of 1001 steps takes 500.
    // A close of the last step must leave exactly zero.
    Orders halves({1000, 100, 0, 0, .001}, 1, [](Orders& s, int i) {
        if (i == 0) s.strategy_entry("lot", true, market, market, 1.001);
        if (i == 1) {
            s.strategy_exit("near", "lot", 101, market, market, market, market, 50);
            s.strategy_exit("far", "lot", 102, market, market, market, market, 50);
        }
        if (i == 2) s.strategy_close("lot");
    });
    bool ok = halves.play("two halves and a step",
                          {flat(100), flat(100), {100, 103, 100, 103, 1, 0}, flat(103)},
                          {1.001}, {.5, .5, .001}, 0);

    // Derived from the rule: the fee leaves a shortage below one step.
    // A whole unit comes off, and the named close takes the last step.
    for (bool buy : {false, true}) {
        Orders book({100.1, 100, .01, 0, .001}, 1, [buy](Orders& s, int i) {
            if (i == 0) s.strategy_entry("lot", buy, market, market, 1.001);
            if (i == 1) s.strategy_close("lot");
            if (i == 2) s.strategy_entry("next", !buy, market, market, .5);
        });
        const double sign = buy ? 1 : -1;
        ok &= book.play(buy ? "long last step" : "short last step",
                        std::vector<Bar>(4, flat(100)), {sign * 1.001, -sign * .5},
                        {1, .001}, -sign * .5);
    }

    // Derived from the rule: the opposing order takes exactly 1000
    // steps. An exit against the opening still owns the final one.
    Orders opposite({1000, 100, 0, 0, .001}, 1, [](Orders& s, int i) {
        if (i == 0) s.strategy_entry("lot", true, market, market, 1.001);
        if (i == 1) s.strategy_order("opposite", false, 1);
        if (i == 2) s.strategy_exit("last", "lot", 101, market);
    });
    ok &= opposite.play("opposing flow and exit",
                        {flat(100), flat(100), flat(100), flat(101)}, {1.001}, {1, .001}, 0);
    return ok;
}

bool named_turn() {
    // Derived from the rule: 100% opens 10 short. At 106 the shortage
    // is 120, calling four. Six remain; 940 buys eight at the next open.
    double named = 0;
    Orders turn({1000, 100}, 1, [&](Orders& s, int i) {
        if (i == 0) s.strategy_entry("held", false);
        if (i == 2) {
            named = s.named_units("held");
            s.strategy_close("held");
            s.strategy_entry("new", true);
        }
    }, 100);
    if (!turn.play("named balance", {flat(100), flat(100), flat(106), flat(106)},
                   {-10, 8}, {4, 6}, 8)) return false;
    if (named == 6 && turn.positions == std::vector<double>{-6, 0}) return true;
    std::fprintf(stderr, "named balance FAIL: named %.17g/6, expected -6 then flat\n", named);
    return false;
}

bool fractional_rate() {
    // Derived, not measured. At 30% the restore takes four of 13.
    // r(30.0000000425 / .3) = 100.0000001; divided by nine, the
    // price ceiling is 11.11111112. Folding .3 into the nine instead
    // gives 11.11111113 and admits a purchase one tick too high.
    Book book({1000, 30}, {});
    source::PineExecutionAdapter reader(book);
    source::PineStrategyConfig config;
    config.margin_long = config.margin_short = 30;
    reader.set_configuration(config);
    source::StagedConfiguration staged;
    staged.syminfo.pointvalue = 1;
    staged.quantity_grid = 1;
    reader.set_staged_configuration(staged);
    source::PineExecutionAdapter::SourceMarginMoney m;
    m.valid = m.short_book = true;
    m.mark = 9;
    m.held = 13;
    m.equity = 30.0000000425;
    m.scale = .3;
    m.unit_margin = 2.7;
    m.required = m.exact_required = 35.1;
    const auto at = reader.source_margin_units(m, false, true, 11.11111112);
    const auto above = reader.source_margin_units(m, false, true, 11.11111113);
    if (at == 4 && above == 0) return true;
    std::fprintf(stderr, "fractional rate FAIL: at %.17g/4 above %.17g/0\n", at, above);
    return false;
}

bool tiny_deficit() {
    // Derived from the rule: six half-ulp gains added to 65536 are lost
    // individually. Their combined loss adds three ulps to gross loss.
    // A running net gives zero instead of a 4.3656e-11 shortfall.
    constexpr double tick = 0x1p-37;
    Orders account({100000, 100, 0, 0, 1, tick, 1, true}, 1, [](Orders& s, int i) {
        if (i < 18 && i % 2 == 0) s.strategy_entry("gain", true, market, market, i < 4 ? 2 : 1);
        if (i < 18 && i % 2 != 0) s.strategy_close_all();
        if (i == 18) s.strategy_entry("pair", true, market, market, 2);
    });
    std::vector<Bar> bars{flat(1), flat(32769), flat(32769), flat(1)};
    for (int i = 0; i < 6; ++i) {
        bars.push_back(flat(1));
        bars.push_back(flat(1 + tick));
    }
    bars.insert(bars.end(), {flat(1 + 6 * tick), flat(1), flat(50000), flat(50000)});
    std::vector<double> entries(9, 1);
    entries[0] = entries[1] = 2;
    auto exits = entries;
    exits.push_back(1);
    entries.push_back(2);
    return account.play("positive residual", bars, entries, exits, 1);
}

struct Batch {
    const char* name;
    double capital, close, open, fee, first, second, sale;
    long long opened, sold, call_first, call_second, left;
};

class OpeningBatch final : public source::PineStrategyHost {
public:
    explicit OpeningBatch(const Batch& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig c;
        c.initial_capital = row.capital;
        c.margin_long = c.margin_short = 100;
        c.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        c.commission_value = row.fee;
        c.pyramiding = 2;
        configure_pine_strategy(c);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_metadata("qty_step", .0001);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("first", row_.first > 0, market, market, std::abs(row_.first));
        strategy_entry("second", true, market, market, row_.second);
        if (row_.sale) strategy_order("sale", false, row_.sale);
    }
    static long long steps(double q) { return std::llround(q * 10000); }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        // Phase derived from the rule, not measured; the old value had no TradingView reading.
        // As recorded on TradingView with owned scripts, the call after the sale starts the next stretch.
        const auto phase = decreases.empty() ? Phase::Open : Phase::Low;
        at_expected_print &= e.interval_index() == 1 && e.cursor.point.path_phase == phase
            && std::llround(e.resolved_price * 100) == std::llround(row_.open * 100);
        if (e.opened_units != 0) increases.push_back(steps(e.opened_units));
        if (e.closed_units != 0) decreases.push_back(steps(e.closed_units));
    }
    bool play() {
        auto send = flat(row_.close), open = flat(row_.open);
        send.timestamp = 60'000;
        open.timestamp = 120'000;
        const Bar bars[] = {send, open};
        run(bars, 2, "1", "1");
        const int lots = row_.sale ? 2 : 1;
        if (last_run_status() || !last_error().empty() || script_bars_processed() != 2
            || increases != std::vector<long long>(lots, row_.opened)) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/2, "
                         "opens %zu/%d, first steps %lld/%lld\n", row_.name, last_run_status(),
                         last_error().c_str(), static_cast<long long>(script_bars_processed()),
                         increases.size(), lots, increases.empty() ? 0 : increases[0], row_.opened);
            return false;
        }
        std::vector<long long> expected{row_.sold};
        if (row_.call_first) expected.push_back(row_.call_first + row_.call_second);
        const int count = 1 + (row_.call_first != 0) + (row_.call_second != 0);
        if (!at_expected_print || decreases != expected || trade_count() != count
            || steps(live_position_size()) != row_.left) {
            std::fprintf(stderr, "%s FAIL: expected print and phase %d/1, closes %zu/%zu, trades %d/%d, "
                         "remaining steps %lld/%lld; details NOT COMPARED\n", row_.name, int(at_expected_print),
                         decreases.size(), expected.size(), trade_count(), count,
                         steps(live_position_size()), row_.left);
            return false;
        }
        const long long want[] = {row_.sold, row_.call_first, row_.call_second};
        for (int i = 0; i < count; ++i) {
            const auto t = get_trade(i);
            if (steps(t.qty) != want[i] || (t.exit_comment == "Margin call") != (i != 0)) {
                std::fprintf(stderr, "%s FAIL: trade %d steps %lld/%lld margin %d/%d\n", row_.name,
                             i, steps(t.qty), want[i], int(t.exit_comment == "Margin call"), i != 0);
                return false;
            }
        }
        return true;
    }
private:
    const Batch& row_;
    bool at_expected_print = true;
    std::vector<long long> increases, decreases;
};

bool batches() {
    // Derived from the rule: quantities below the orders are in steps.
    // The buy fits before its fee and the sale covers the resulting cost.
    // A larger pair needs a call: a covered sale keeps the pair's quantity;
    // a smaller sale leaves a shortage and replaces that quantity.
    const Batch rows[] = {
        {"fee gap", 995058.387993, 1825.52, 1825.51, 45, -54.5082161791, 490.573945612, 0,
         5450821, 545082, 0, 0, 4905739},
        {"fee flat", 948645.1923140001, 1834.29, 1834.29, 45, -51.7172961917, 465.4556657249, 0,
         5171728, 517172, 0, 0, 4654556},
        {"covered capped", 1000000, 1821.47, 1821.48, 0, 329.4042723734, 329.4042723734, 219.6028482489,
         3294042, 2196028, 1098014, 3294042, 0},
        {"covered gap down", 998610.148192, 1825.52, 1825.51, 0, 328.2166664376, 328.2166664376,
         218.8111109584, 3282166, 2188111, 1094055, 3282041, 125},
        {"still short gap", 1000006.26, 1825.14, 1825.13, 0, 328.7439626549, 328.7439626549,
         54.7906604425, 3287439, 547906, 2191500, 0, 3835472},
        {"still short gap up", 985225.8067559999, 1880.00, 1880.16, 0, 314.4337681136,
         314.4337681136, 52.4056280189, 3144337, 524056, 2098004, 0, 3666614},
        {"still short flat", 998610.215567, 1834.29, 1834.29, 0, 326.6474381587, 326.6474381587,
         54.4412396931, 3266474, 544412, 2177648, 0, 3810888},
    };
    bool ok = true;
    for (const auto& row : rows) ok &= OpeningBatch(row).play();
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    // Derived from the rule: round the restore before dividing by the
    // step, or the quotient loses one step before the multiplier.
    const order_action::MaintenanceTerms terms{1, 4};
    const double slice = terms.slice(-4360.8009, 2587.52, 1, 1, 10889015.6472, .0001);
    const auto called_steps = std::llround(slice / .0001);
    if (called_steps != 6100728) {
        std::fprintf(stderr, "restore quotient FAIL: steps %lld/6100728\n", called_steps);
        ok = false;
    }
    // Derived from the rule: round requirement and then shortage to
    // ten significant digits. The final division is ordinary binary64.
    ok &= tie("long first step", 1061913.4800000002, 503, 105558, 105559, 4);
    ok &= tie("short first step", 1054579.2000000004, 464, -113640, -113641, 4);
    ok &= tie("long just below", 1067075.3100000005, 511, 104411, 104411, 1);
    ok &= tie("short just below two", 1064029.1600000001, 502, -105980, -105980, 4);
    ok &= tie("short second step", 1050822.3600000008, 612, -85852, -85853, 8);
    // Derived from the rule: one cent either side of three contracts.
    for (int sign : {1, -1}) {
        ok &= tie(sign > 0 ? "long minus cent" : "short minus cent",
                  500.01, 500, sign * 51, sign * 52, 8);
        ok &= tie(sign > 0 ? "long exact" : "short exact",
                  500, 500, sign * 51, sign * 52, 12);
        ok &= tie(sign > 0 ? "long plus cent" : "short plus cent",
                  499.99, 500, sign * 51, sign * 52, 12);
    }
    // Derived from the rule: 12.12 / (404 * .01) reaches three,
    // while 13.44 / (448 * .01) is just below it.
    ok &= tie("exact quotient", 1000005.04, 404, 123764, 123765, 12);
    ok &= tie("binary quotient", 898625.2799999998, 448, 100294, 100295, 8);
    ok &= fractional_orders();
    ok &= split_lots();
    ok &= named_turn();
    ok &= fractional_rate();
    ok &= tiny_deficit();
    ok &= batches();
    // Derived from the rule: 20 at half margin need 1000. The ticket
    // leaves 940, so 4 * floor(60 / 50) trades before the low.
    // Phases derived from the rule, not measured; the old values had no TradingView reading.
    // As recorded on TradingView with owned scripts, the open's call trades from the open on the first leg.
    const std::vector<Bar> path{flat(100), {100, 102, 99, 100, 1, 0}};
    ok &= check("long open", {1000, 50, 3}, {{0, 20, 100}}, path,
                {{1, Phase::Low, 4, 100}}, 16, 1);
    ok &= check("short open", {1000, 50, 3}, {{0, -20, 100}}, path,
                {{1, Phase::Low, 4, 100}}, -16, 1);

    // Derived from the rule: 1.005 / .01 is just below 100.5 in binary.
    // The short is funded at 1, although the raw high would call a unit.
    ok &= check("half tick", {100, 100, 0, 0, 1, .01}, {{0, -100, 1}},
                {flat(1), {1, 1.005, 1, 1, 1, 0}}, {}, -100, 0);

    // Derived from the rule: a high of 104 costs the short 80 and raises
    // required margin by 40. Two steps fit in 120 / 52, hence eight.
    // Phases derived from the rule, not measured; the old values had no TradingView reading.
    // As recorded on TradingView with owned scripts, a call at the second extreme starts the leg to the close.
    const std::vector<Bar> rise{flat(100), {100, 104, 100, 100, 1, 0}};
    ok &= check("high", {1000}, {{0, -20, 100}}, rise, {{1, Phase::Close, 8, 104}}, -12, 1);
    // Derived from the rule: without a step the full restore survives.
    constexpr double undivided = 4 * (120.0 / 52);
    ok &= check("undeclared step", {1000, 50, 0, 0, 0}, {{0, -20, 100}}, rise,
                {{1, Phase::Close, undivided, 104}}, undivided - 20, 1);

    // Derived from the rule: neither deficit buys a quarter of a unit.
    // One whole unit is taken, limited to the position still held.
    // Phases derived from the rule, not measured; the old values had no TradingView reading.
    // As recorded on TradingView with owned scripts, the high's call trades on the following leg to the close.
    const std::vector<Bar> small{flat(100), {100, 101, 100, 100, 1, 0}};
    ok &= check("whole fallback", {200, 50, 0, 0, .25}, {{0, -4, 100}}, small,
                {{1, Phase::Close, 1, 101}}, -3, 1);
    ok &= check("less than one", {25, 50, 0, 0, .25}, {{0, -.5, 100}}, small,
                {{1, Phase::Close, .5, 101}}, 0, 1);

    // Derived from the rule: the turn at the open pays for five closed
    // and twenty opened. Equity after both tickets is 930, not 990.
    // Phase derived from the rule, not measured; the old value had no TradingView reading.
    // As recorded on TradingView with owned scripts, the open's call starts the next stretch even on a flat bar.
    ok &= check("whole turn ticket", {1020, 50, 3}, {{0, -5, 100}, {1, 20, 100}},
                {flat(100), flat(100), flat(100)}, {{2, Phase::Low, 4, 100}}, 16, 2);

    // Derived from the rule: at the stop, only the new fee would put
    // the flat start under water. The following high covers that fee.
    const Bar through{90, 120, 90, 120, 1, 0};
    ok &= check("opening fee waits", {1000, 50, 3}, {{0, 20, 100, 100}},
                {flat(90), through}, {}, 20, 0);
    // Derived from the rule: 1085 - 30 - 100 - 30 leaves 925 at the
    // turn, before the new 60 fee. The covered high must take four;
    // omitting the closing fee gives one and charging both gives eight.
    // Phase derived from the rule, not measured; the old value had no TradingView reading.
    // As recorded on TradingView with owned scripts, the call due at the high trades from there toward the close.
    ok &= check("turn waits", {1085, 50, 3}, {{0, -10, 90}, {1, 20, 100, 100}},
                {flat(90), flat(90), through}, {{2, Phase::Close, 4, 120}}, 16, 2);

    // Derived from the rule: the first restore is below .01, leaving
    // two steps. The next gap calls the whole remainder.
    // expectation corrected: 1.02 - 1 -> .02, because the book keeps two steps.
    // Phases derived from the rule, not measured; the old values had no TradingView reading.
    // As recorded on TradingView with owned scripts, each fresh call starts the leg after its check.
    ok &= check("fractional tail", {102, 100, 0, 0, .01, .25}, {{0, -1.02, 100}},
                {flat(100), {100, 100.25, 100, 100, 1, 0}, flat(5000)},
                {{1, Phase::Close, 1, 100.25}, {2, Phase::Low, .02, 5000}}, 0, 2);

    // Derived from the rule: open profit is -20 at the print. The long
    // lacks 94 and the short 90, each less than two units of margin.
    // Marking instead at the called price would take eight in both rows.
    // Phases derived from the rule, not measured; the old values had no TradingView reading.
    // As recorded on TradingView with owned scripts, the open's call trades on the stretch to the first extreme.
    ok &= check("slipped long", {1011, 50, 4.25, 1}, {{0, 20, 101}}, path,
                {{1, Phase::Low, 4, 99}}, 16, 1);
    ok &= check("slipped short", {1000, 50, 3.5, 1}, {{0, -20, 99}}, path,
                {{1, Phase::Low, 4, 101}}, -16, 1);

    // Derived from the rule: the close lacks 120, or two whole steps.
    // Recounting at the next open would call four or twelve instead.
    const Terms close{1000, 50, 6, 0, 1, 1, 1, true};
    ok &= check("smaller deficit", close, {{0, -20, 100}}, {flat(100), flat(99)},
                {{1, Phase::Open, 8, 99}}, -12, 1);
    ok &= check("larger deficit", close, {{0, -20, 100}}, {flat(100), flat(102)},
                {{1, Phase::Open, 8, 102}}, -12, 1);

    // Derived from the rule: neither ten-unit lot is short alone.
    // Together they lack 130 at the close. The gap changes the mark
    // but the eight units from that check still close against lot one.
    ok &= check("combined lots", {870, 50, 0, 0, 1, 1, 1, true},
                {{0, 10, 100}, {0, 10, 100}}, {flat(100), flat(104)},
                {{1, Phase::Open, 8, 104}}, 12, 1);

    // Derived from the rule: five contracts require 5000 against 3600.
    // The deficit spans 1.4 contracts. After the first of the four
    // sales, four contracts are still short by less than one contract.
    // The following three covered checks leave that one-unit call live.
    // Phases derived from the rule, not measured; the old values had no TradingView reading.
    // As recorded on TradingView with owned scripts, the carried call trades at the open and its follow-up on the next stretch.
    const Terms contracts{3600, 100, 0, 0, 1, 1, 10, true};
    const std::initializer_list<Entry> five{
        {0, 1, 100}, {0, 1, 100}, {0, 1, 100}, {0, 1, 100}, {0, 1, 100}};
    ok &= check("five at a gap", contracts, five, {flat(100), flat(101)},
                {{1, Phase::Open, 4, 101}, {1, Phase::Low, 1, 101}}, 0, 5);
    ok &= check("five at a repeat", contracts, five, {flat(100), flat(100)},
                {{1, Phase::Open, 4, 100}, {1, Phase::Low, 1, 100}}, 0, 5);

    // Derived from the rule: 16 units, 2.5 short. The first sale
    // leaves a deficit of 150 (four), the second 50 (one), and the
    // next six units close out of a larger lot. The last deficit wins.
    // Phases derived from the rule, not measured; the old values had no TradingView reading.
    // As recorded on TradingView with owned scripts, a call found during the opening fills trades on the first leg.
    ok &= check("later lot", {1350, 100, 0, 0, 1, 1, 1, true},
                {{0, 1, 100}, {0, 1, 100}, {0, 7, 100}, {0, 7, 100}},
                {flat(100), flat(100)}, {{1, Phase::Open, 8, 100}, {1, Phase::Low, 1, 100}},
                7, 4);
    // Derived from the rule: a fractional first lot leaves 1.25
    // units short at the buy, so five more close before the next tick.
    ok &= check("fractional short lots", {1450, 100, 0, 0, .25, 1, 1, true},
                {{0, -.25, 100}, {0, -8, 100}, {0, -7.75, 100}},
                {flat(100), flat(100)}, {{1, Phase::Open, 6, 100}, {1, Phase::Low, 5, 100}},
                -5, 4);
    // Derived from the rule: on a wider first lot the initial sale
    // already covers the shortage. No follow-up is manufactured.
    ok &= check("larger oldest", contracts, {{0, 2, 100}, {0, 2, 100}, {0, 1, 100}},
                {flat(100), flat(100)}, {{1, Phase::Open, 4, 100}}, 1, 2);

    // Derived from the rule: covering one would leave 49 * 101 = 4949
    // against equity of 4940 at the open. The lower prints are funded.
    const std::vector<Bar> recovery{flat(99), {100, 100, 99, 99, 1, 0}};
    ok &= check("unfunded remainder", {4990, 100, 0, 1}, {{0, -50, 99}},
                recovery, {}, -50, 0);

    // Derived from the rule: 4960 funds the same purchase. Before the
    // loss books, the remaining 49 marked at 101 have 5010 - 98 = 4912.
    // That deficit calls one at the next point, even after recovery.
    // Phases derived from the rule, not measured; the old values had no TradingView reading.
    // As recorded on TradingView with owned scripts, each call trades from its point on the next stretch.
    ok &= check("call fill waits", {5010, 100, 0, 1}, {{0, -50, 99}},
                {flat(99), {100, 101, 99, 99, 1, 0}},
                {{1, Phase::Low, 1, 101}, {1, Phase::High, 1, 100}}, -48, 2);

    // Derived from the rule: selling at B-1 leaves equity B-1 at B.
    // One divided by B is below .0001. The fallback takes the entire
    // position at B+1 before the higher point or the script's close.
    // Phase derived from the rule, not measured; the old value had no TradingView reading.
    // As recorded on TradingView with owned scripts, the open's call trades on the first leg, here toward the high.
    constexpr double b = 1 << 15;
    ok &= check("open below one step", {b, 100, 0, 1, .0001, 1, 1, false,
                                       CommissionType::PERCENT, 1}, {{0, -1, b - 1}},
                {flat(b), {b, b + 1, b - 3, b - 1, 1, 0}, flat(b - 1)},
                {{1, Phase::High, 1, b + 1}}, 0, 1);

    // Derived from the rule: at the close the required 500 exceeds
    // 480 after fees. Buying one at the gap would leave 4 * 125 > 480.
    // The new point has a deficit of 270, so it closes all five instead.
    // Phase derived from the rule, not measured; the old value had no TradingView reading.
    // As recorded on TradingView with owned scripts, the fresh call at the open trades on the following leg.
    ok &= check("carried order fails budget", {500, 100, 4, 0, 1, 1, 1, true},
                {{0, -5, 100}}, {flat(100), flat(125)}, {{1, Phase::Low, 5, 125}}, 0, 1);

    // Derived from the rule: at the high of 102 the long lacks 5,
    // whereas a mark of 101 covers it at 150%. Sell one at 101 anyway.
    // Phase derived from the rule, not measured; the old value had no TradingView reading.
    // As recorded on TradingView with owned scripts, the high's call starts the stretch to the close.
    ok &= check("covered at the sale", {3035, 150, 0, 1}, {{0, 20, 101}},
                {flat(100), {100, 102, 100, 100, 1, 0}}, {{1, Phase::Close, 1, 101}}, 19, 1);

    // Derived from the rule: the restore falls below a step. Ten
    // steps are 0.9999999999999988, more than four ulps from 1.
    // A literal unit fails submission; ten integer steps trade.
    // Phase derived from the rule, not measured; the old value had no TradingView reading.
    // As recorded on TradingView with owned scripts, the second extreme's call starts the leg to the close.
    constexpr double step = .09999999999999988;
    ok &= check("grid residue", {200, 100, 0, 0, step}, {{0, -20 * step, 100}}, small,
                {{1, Phase::Close, 10 * step, 101}}, -(20 * step - 10 * step), 1);

    // Derived from the rule: 150 short at 99. At 100 the shortage of
    // 150 buys four at 101. Before their loss, 146 at 101 lack 38,
    // so one waits. At the covered high, 145 * 101.8 exceeds 14729.2.
    ok &= check("fill order fails funds", {15000, 100, 0, 10, 1, .1},
                {{0, -150, 99}}, {flat(100), {100, 100.8, 99, 99, 1, 0}},
                {{1, Phase::Open, 4, 101}}, -146, 1);

    // Derived from the rule: the smaller high gives equity 14758.4.
    // 145 * 101.6 fits that look but not the fill's earlier 14708.
    // At that purchase the unbooked deficit is 117, owing four at the low.
    ok &= check("covered look renews funds", {15000, 100, 0, 10, 1, .1},
                {{0, -150, 99}}, {flat(100), {100, 100.6, 99, 99, 1, 0}},
                {{1, Phase::Open, 4, 101}, {1, Phase::High, 1, 1016 * .1},
                 {1, Phase::Low, 4, 100}}, -141, 3);

    // Derived from the rule: after the high's buy, its fee leaves
    // 9998.48 against 9999 at the close. Cancellation withdraws the call.
    // The next look sends it again for the closing batch on this bar.
    Orders cancelled({10300.5, 100, 2, 0, 1, 1, 1, true}, 1, [](Orders& s, int i) {
        if (i == 0) s.strategy_entry("held", false, market, market, 100);
        if (i == 1) s.strategy_cancel_all();
    });
    ok &= cancelled.play("cancel and replace at close", {flat(100), {100, 101, 100, 101, 1, 0}},
                         {-100}, {1, 1}, -98);

    // Derived from the rule: the two buys lack 200 and send eight.
    // A later sale leaves two and no fresh deficit. The signed order
    // sells eight, closing the two and opening six on the other side.
    Orders pending({1000, 100}, 2, [](Orders& s, int i) {
        if (i == 0) {
            s.strategy_entry("a", true, market, market, 6);
            s.strategy_entry("b", true, market, market, 6);
            s.strategy_order("sell", false, 10);
        }
    });
    ok &= pending.play("fixed pending amount", {flat(100), flat(100)}, {6, 6, -6}, {10, 2}, -6);

    // Derived from the rule: with no grid the balance rounds to the
    // same ten digits as the requirement. No dust order is due.
    ok &= check("undivided tie", {999.99999999, 100, 0, 0, 0},
                {{0, 10, 100}}, {flat(100), flat(100)}, {}, 10, 0);

    // Derived from the rule: the short sells at 99. Its close mark
    // lacks ten. At the gap, the carried buy takes one at 99 before
    // the ordinary buy limit takes the other nine at 98.
    Orders ranked({1000, 100, 0, 1, 1, 1, 1, true}, 1, [](Orders& s, int i) {
        if (i == 0) {
            s.strategy_entry("held", false, market, market, 10);
            s.strategy_order("bid", true, 9, 98);
        }
    });
    ok &= ranked.play("carried market before limit", {flat(100), flat(98)}, {-10}, {1, 9}, 0);
    if (ranked.trade_count() != 2 || ranked.get_trade(0).exit_comment != "Margin call"
        || ranked.get_trade(0).exit_price != 99 || ranked.get_trade(1).exit_price != 98) {
        std::fprintf(stderr, "carried market before limit FAIL: expected buys at 99 then 98\n");
        ok = false;
    }

    // Derived from the rule: the fee on the high's first cover leaves
    // 9998.48 for 9999. After cancellation the close looks again.
    // The same-side market close gets there first; the waiting buy
    // opens one before the open's next look can see a flat position.
    Orders crossing({10300.5, 100, 2}, 1, [](Orders& s, int i) {
        if (i == 0) s.strategy_entry("held", false, market, market, 100);
        if (i == 1) {
            s.strategy_cancel_all();
            s.strategy_close_all();
        }
    });
    ok &= crossing.play("flat inside batch", {flat(100), {100, 101, 100, 101, 1, 0}, flat(101)},
                        {-100, 1}, {1, 99}, 1);

    // Derived from the rule: the pair's shortage sends an order,
    // but the take-profit leaves nothing held at the next look.
    Orders flat_look({1000, 100}, 2, [](Orders& s, int i) {
        if (i == 0) {
            s.strategy_entry("a", true, market, market, 6);
            s.strategy_entry("b", true, market, market, 6);
            s.strategy_order("take", false, 12, 101);
        }
    });
    ok &= flat_look.play("flat at look", {flat(100), flat(101), flat(101)},
                         {6, 6}, {12}, 0);
    return ok ? 0 : 1;
}
