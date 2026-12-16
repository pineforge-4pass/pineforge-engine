#include "../src/native_execution_consumer.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <functional>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr auto call = "__kernel_liquidation__";

// Positive transactions buy, negative transactions sell. Include openings:
// a call can still trade after another order has taken the whole position.
struct Fill {
    std::string id;
    int bar;
    double units;
    double price;
};

class FillLog {
public:
    void record(const BacktestEngine& engine, const no::ExecutionAppliedEvent& fill) {
        double units = fill.opened_units;
        if (fill.closed_units != 0) {
            const auto lot = engine.get_trade(static_cast<int>(fill.first_trade_index));
            units += lot.is_long ? -fill.closed_units : fill.closed_units;
        }
        fills_.push_back({fill.request().label, fill.interval_index(), units, fill.resolved_price});
    }

    bool check(const char* row, const NativeStrategyHost& host, int count,
               std::initializer_list<Fill> expected, double position) const {
        if (host.last_run_status() || !host.last_error().empty() || host.script_bars_processed() != count) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/%d\n",
                         row, host.last_run_status(), host.last_error().c_str(),
                         static_cast<long long>(host.script_bars_processed()), count);
            return false;
        }
        if (fills_.size() != expected.size()) {
            std::fprintf(stderr, "%s FAIL: fills %zu/%zu, details NOT COMPARED\n",
                         row, fills_.size(), expected.size());
            for (const auto& f : fills_)
                std::fprintf(stderr, "%s: %s bar %d signed units %g price %g\n",
                             row, f.id.c_str(), f.bar, f.units, f.price);
            return false;
        }
        std::size_t i = 0;
        for (const auto& want : expected) {
            const auto& got = fills_[i++];
            if (got.id != want.id || got.bar != want.bar || got.units != want.units
                || got.price != want.price) {
                std::fprintf(stderr, "%s FAIL: fill %zu id %s/%s bar %d/%d signed units "
                             "%g/%g price %g/%g\n", row, i, got.id.c_str(), want.id.c_str(),
                             got.bar, want.bar, got.units, want.units, got.price, want.price);
                return false;
            }
        }
        const double held = host.physical_position().signed_units;
        if (held == position) return true;
        std::fprintf(stderr, "%s FAIL: position %g/%g\n", row, held, position);
        return false;
    }

private:
    std::vector<Fill> fills_;
};

class Book final : public NativeStrategyHost {
public:
    using Script = std::function<void(Book&, int)>;
    Book(double capital, double rate, Script script, double fee = 0,
         NativeCloseExecution close = NativeCloseExecution::NextEligiblePoint)
        : rate_(rate), script_(script) {
        spec_.identity = {"fixed-books", 1};
        spec_.input_tf = spec_.script_tf = "1";
        spec_.tickerid = "AAA:XXX";
        spec_.timezone = "UTC";
        spec_.session = "24x7";
        spec_.initial_capital = capital;
        spec_.point_value = spec_.account_fx = spec_.price_tick = 1;
        spec_.quantity_grid = 1;
        spec_.fee_kind = NativeFeeKind::CashPerUnit;
        spec_.fee_value = fee;
        spec_.close_execution = close;
        auto& model = spec_.margin.emplace();
        model.maintenance_long = model.maintenance_short = rate;
        model.check = NativeLiquidationCheck::PathAdverseExtremeMark;
    }

    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        script_(*this, ctx.coordinate.interval_index);
    }

    // Equal ranks use normal queue order, including a close sent before a call.
    void send(no::Request request, bool buy) {
        request.fill_priority = no::fill_point_priority(request.trigger, buy);
        accepted_ &= submit(request).status == no::SubmitStatus::Accepted;
    }

    void cancel_orders() {
        NativeExecutionConsumer::bound(*this).withdraw_waiting_margin(*this);
        cancel_all();
    }

    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext&) override {
        auto& consumer = NativeExecutionConsumer::bound(*this);
        if (fill.opened_units != 0 && !consumer.has_position_margin())
            consumer.set_position_margin(*this, {rate_, 4}, fill);
        log_.record(*this, fill);
    }

    bool check(const char* row, std::vector<Bar> bars, std::initializer_list<Fill> expected,
               double position) {
        int count = 0;
        for (auto& bar : bars) bar.timestamp = ++count * 60'000;
        const auto setup = configure_native(spec_);
        if (setup.status != NativeSetupStatus::Applied) {
            std::fprintf(stderr, "%s NOT COMPARED: setup %d/%d\n", row, int(setup.status),
                         int(NativeSetupStatus::Applied));
            return false;
        }
        run(bars.data(), count);
        if (!accepted_) {
            std::fprintf(stderr, "%s NOT COMPARED: orders accepted %d/1\n", row, int(accepted_));
            return false;
        }
        return log_.check(row, *this, count, expected, position);
    }

private:
    NativeRunSpec spec_;
    double rate_;
    Script script_;
    bool accepted_ = true;
    FillLog log_;
};

class ScriptBook final : public source::PineStrategyHost {
public:
    using Script = void (*)(ScriptBook&, int);
    ScriptBook(double capital, int slip, bool on_close, Script script) : script_(script) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = slip;
        config.process_orders_on_close = on_close;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override { script_(*this, pine_bar_index()); }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        log_.record(*this, fill);
    }

    bool check(const char* row, std::vector<Bar> bars, std::initializer_list<Fill> expected) {
        int count = 0;
        for (auto& bar : bars) bar.timestamp = ++count * 60'000;
        run(bars.data(), count, "1", "1");
        return log_.check(row, *this, count, expected, 0);
    }

private:
    Script script_;
    FillLog log_;
};

Bar flat(double p) { return {p, p, p, p, 1, 0}; }
// Keep the opening print distinct from both extremes and the close.
Bar gap(double p) { return {p, p + 2, p - 1, p + 1, 1, 0}; }

bool beside_stop(const char* row, bool buy, double open, std::initializer_list<Fill> expected,
                 double position) {
    Book book(10000, 1, [buy](Book& b, int i) {
        if (i != 0) return;
        b.send({no::Transact{buy ? 100.0 : -100.0}, "N", ""}, buy);
        b.send({no::Transact{buy ? 10.0 : -10.0}, "S", "", no::Stop{buy ? 101.0 : 99.0}}, buy);
    }, 1, NativeCloseExecution::AfterCalculation);
    return book.check(row, {flat(100), gap(open)}, expected, position);
}

bool beside_close(const char* row, double qty, std::initializer_list<Fill> expected,
                  double position) {
    Book book(2200, .5, [qty](Book& b, int i) {
        if (i == 0) b.send({no::Transact{40}, "N", "", no::Stop{110}}, true);
        if (i == 1) {
            b.cancel_orders();
            b.send({no::Reduce{no::ExplicitUnits{qty}}, "K", ""}, false);
        }
    });
    // The low precedes the entry. Only the close is short: 2000 - 1800 = 200.
    return book.check(row, {flat(100), {100, 111, 99, 100, 1, 0}, gap(100)}, expected, position);
}
} // namespace

int main() {
    // R1, recording 1: a passed buy stop precedes a call that cannot fit.
    // Derived, not measured: 9900 / 96 < 104. The new deficit is 1150.
    bool ok = beside_stop("R1", true, 104,
        {{"N", 0, 100, 100}, {"S", 1, 10, 104}, {call, 1, -44, 104}}, 66);

    // R2, recording 1: the same call fits without counting the stop's units.
    // Derived, not measured: 9900 / 96 > 102. The remaining deficit is 726.
    ok &= beside_stop("R2", true, 102,
        {{"N", 0, 100, 100}, {"S", 1, 10, 102}, {call, 1, -4, 102}, {call, 1, -28, 102}}, 78);

    // R3, recording 1: a waiting buy trades before the passed sell stop.
    // Derived, not measured: 106 * 98 - (9900 + 200 - 4 - 10) = 302.
    ok &= beside_stop("R3", false, 98,
        {{"N", 0, -100, 100}, {call, 1, 4, 98}, {"S", 1, -10, 98}, {call, 1, 12, 98}}, -94);

    // R4, recording 2: closing half the shortage sends another call.
    // Derived, not measured: the old call takes 16. Excluding K's loss
    // leaves 38 * 50 - 1820 = 80 short, so four still trade after it.
    ok &= beside_close("R4", 2,
        {{"N", 1, 40, 110}, {"K", 2, -2, 100}, {call, 2, -16, 100},
         {call, 2, -4, 100}}, 18);

    // R5, recording 2: closing twice the shortage leaves only the old call.
    // Derived, not measured: 32 * 50 is covered; the old 16 still sell.
    ok &= beside_close("R5", 8,
        {{"N", 1, 40, 110}, {"K", 2, -8, 100}, {call, 2, -16, 100}}, 16);

    // Recorded on TradingView (recovery reading).
    Book inside(1040, .5, [](Book& b, int i) {
        if (i == 0) b.send({no::Transact{-10}, "first", ""}, false);
        if (i == 1) b.send({no::Transact{30}, "turn", "", no::Stop{100}}, true);
    });
    ok &= inside.check("R6", {flat(90), flat(90), {90, 120, 89, 110, 1, 0}, flat(110)},
        {{"first", 1, -10, 90}, {"turn", 2, 30, 100}, {call, 2, -4, 120}}, 16);

    // R7, native control: the call still trades from flat at the open.
    // Derived, not measured: 400 short sends 32. The eight left at send
    // fit at 110; pricing 32 as a new opening against 1600 would fail.
    Book whole(2400, .5, [](Book& b, int i) {
        if (i == 0) b.send({no::Transact{40}, "N", "", no::Stop{120}}, true);
        if (i == 1) {
            b.cancel_orders();
            b.send({no::Flatten{}, "close_all", ""}, false);
        }
    });
    ok &= whole.check("R7 native", {flat(100), {100, 121, 99, 100, 1, 0}, gap(110)},
        {{"N", 1, 40, 120}, {"close_all", 2, -40, 110}, {call, 2, -32, 110}}, -32);

    // The main line gives the earlier buy its turn before the carried call.
    Book cover(450, .5, [](Book& b, int i) {
        if (i == 0) b.send({no::Transact{-10}, "short", "", no::Stop{90}}, false);
        if (i == 1) {
            b.cancel_orders();
            b.send({no::Transact{2}, "cover", ""}, true);
        }
    });
    // At 92, 460 required - (450 - 20) = 30 short, less than 46 per unit.
    // The next open buys both orders: -10 + 2 + 1 = -7.
    ok &= cover.check("older buy before call", {flat(100), {100, 101, 89, 92, 1, 0}, flat(90)},
        {{"short", 1, -10, 90}, {"cover", 2, 2, 90}, {call, 2, 1, 90}}, -7);
    return ok ? 0 : 1;
}
