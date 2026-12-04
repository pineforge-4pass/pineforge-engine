#include "l8d_twin_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace pineforge;
using l8d_test::missing;

namespace {
constexpr double signal_price = 20.0;

struct Order {
    double capital;
    double prior;  // Negative for a short.
    bool buy;
    double quantity;  // Omitted for 100 percent of equity.
    double next_open;
    CommissionType fee_type = CommissionType::PERCENT;
    double fee = 0.0;
    double prior_price = signal_price;
    bool close_seed = false;
    double stop = missing;
    double pointvalue = 50.0;
};

struct Outcome {
    double position;
    bool prior_exit = false;
    double called = 0.0;
};

class EntrySequence final : public source::PineStrategyHost {
public:
    explicit EntrySequence(const Order& order) : order_(order) {
        auto config = l8d_test::fixed_config(order.capital, 1.0, 1);
        if (std::isnan(order.quantity)) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = 100.0;
        }
        config.commission_type = static_cast<int>(order.fee_type);
        config.commission_value = order.fee;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        positions.push_back(live_position_size());
        if (pine_bar_index() == 0 && order_.prior != 0.0)
            strategy_entry("First", order_.prior > 0.0, missing, missing, std::abs(order_.prior));
        if (pine_bar_index() == 2) {
            if (order_.close_seed) strategy_close("First", "close seed");
            strategy_entry("Entry", order_.buy, missing, order_.stop, order_.quantity);
        }
    }

    std::vector<double> positions;
    int entry_fills = 0;
    double entry_opened = 0.0;
    double entry_closed = 0.0;
    double entry_price = missing;
    std::int64_t entry_bar_time = -1;
    double seed_closed = 0.0;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        if (event.request().comment == "close seed") seed_closed += event.closed_units;
        if (event.request().label == "Entry") {
            ++entry_fills;
            entry_opened = event.opened_units;
            entry_closed = event.closed_units;
            entry_price = event.resolved_price;
            entry_bar_time = context.script_bar_open_ms;
        }
    }
    const Order& order_;
};

int failures = 0;

SymInfo futures_symbol(double pointvalue = 50.0) {
    SymInfo symbol{};
    symbol.type = "futures";
    symbol.pointvalue = pointvalue;
    symbol.mintick = 1.0;
    symbol.qty_step = 1.0;
    return symbol;
}

void check(const char* row, const Order& order, const Outcome& want) {
    const int before = failures;
    EntrySequence strategy(order);
    const Bar bars[] = {
        l8d_test::point(order.prior_price, 60'000),
        l8d_test::point(order.prior_price, 120'000),
        l8d_test::point(signal_price, 180'000),
        l8d_test::point(order.next_open, 240'000),
        l8d_test::point(order.next_open, 300'000),
    };
    strategy.run(bars, 5, "1", "1", {}, futures_symbol());
    if (!strategy.last_error().empty() || strategy.positions.size() != 5) {
        std::fprintf(stderr, "%s: NOT COMPARED: bars %zu expected 5, error '%s' expected ''\n",
                     row, strategy.positions.size(), strategy.last_error().c_str());
        ++failures;
        return;
    }
    const auto expect = [&](const char* field, double actual, double expected) {
        if (actual != expected) {
            std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", row, field, actual, expected);
            ++failures;
        }
    };
    expect("before first order", strategy.positions[0], 0);
    expect("first fill bar", strategy.positions[1], order.prior);
    expect("order bar", strategy.positions[2], order.prior);
    expect("fill bar", strategy.positions[3], want.position);
    expect("last bar", strategy.positions[4], want.position);
    const double opened = want.prior_exit || order.prior == 0.0
        ? std::abs(want.position) + want.called : 0.0;
    expect("entry fills", strategy.entry_fills, want.prior_exit || opened > 0.0);
    expect("whole opening", std::abs(strategy.entry_opened), opened);

    const int trades = static_cast<int>(want.prior_exit) + static_cast<int>(want.called > 0.0);
    if (strategy.trade_count() != trades) {
        std::fprintf(stderr, "%s: FAIL trades %d expected %d; trade details NOT COMPARED\n",
                     row, strategy.trade_count(), trades);
        ++failures;
        return;
    }
    if (want.prior_exit) {
        const auto& prior = strategy.get_trade(0);
        expect("first entry id", prior.entry_id == "First", true);
        expect("reversal exit id", prior.exit_id == "Entry", true);
        expect("reversal exit", prior.exit_comment != "Margin call", true);
        expect("first side", prior.is_long, order.prior > 0.0);
        expect("first size", prior.qty, std::abs(order.prior));
        expect("first entry bar", prior.entry_bar_index, 1);
        expect("first exit bar", prior.exit_bar_index, 3);
        expect("reversal price", prior.exit_price, order.next_open);
    }
    if (want.called > 0.0) {
        const auto& call = strategy.get_trade(trades - 1);
        expect("called entry id", call.entry_id == "Entry", true);
        expect("call reason", call.exit_comment == "Margin call", true);
        expect("called side", call.is_long, order.buy);
        expect("call size", call.qty, want.called);
        expect("entry bar", call.entry_bar_index, 3);
        expect("call bar", call.exit_bar_index, 3);
        expect("entry price", call.entry_price, order.next_open);
        expect("call price", call.exit_price, order.next_open);
    }
    if (failures == before) std::printf("%s: PASS\n", row);
}

using Prints = std::array<double, 6>;  // Six 10-second prints per chart minute.

Prints point_prints(double price) {
    return {price, price, price, price, price, price};
}

enum class Observation { SeparateClose, Fill, Refusal, Call, NoCall };

// off_call >= 0 gives the run without the magnifier its own first-call size.
// clear_fill_bar also requires, with the magnifier, no margin call anywhere on the fill bar.
void short_row(const char* row, const Order& order, Observation observation,
               double call_size = 0.0, const Prints* fill_path = nullptr,
               double off_call = -1.0, bool clear_fill_bar = false) {
    const int before = failures;
    const auto path = fill_path ? *fill_path : point_prints(order.next_open);
    const double fill = !std::isfinite(order.stop) ? path.front()
        : order.buy ? std::max(order.stop, path.front()) : std::min(order.stop, path.front());
    for (const bool magnified : {false, true}) {
        const char* mode = magnified ? "10S magnifier" : "OHLC";
        EntrySequence strategy(order);
        std::vector<Bar> bars;
        for (int i = 0; i < 5; ++i) {
            const auto time = (i + 1) * 60'000;
            const auto prints = i == 3 ? path : point_prints(
                i < 2 ? order.prior_price : i == 2 ? signal_price : path.back());
            if (magnified) {
                for (int j = 0; j < 6; ++j)
                    bars.push_back({prints[j], prints[j], prints[j], prints[j], 0.0, time + j * 10'000});
            } else {
                const auto extrema = std::minmax_element(prints.begin(), prints.end());
                bars.push_back({prints.front(), *extrema.second, *extrema.first, prints.back(), 0.0, time});
            }
        }
        strategy.run(bars.data(), static_cast<int>(bars.size()), magnified ? "10S" : "1",
                     "1", {}, futures_symbol(order.pointvalue), nullptr, magnified);
        const auto* spec = strategy.native_state().spec;
        const bool lower_path = spec && spec->intrabar.lower();
        if (!strategy.last_error().empty() || strategy.positions.size() != 5 || lower_path != magnified) {
            std::fprintf(stderr, "%s (%s): NOT COMPARED: bars %zu expected 5, lower path %d expected %d,"
                         " error '%s' expected ''\n", row, mode, strategy.positions.size(), lower_path,
                         magnified, strategy.last_error().c_str());
            ++failures;
            continue;
        }
        if (strategy.positions[2] != order.prior) {
            std::fprintf(stderr, "%s (%s): NOT COMPARED: order-bar position %.17g expected %.17g\n",
                         row, mode, strategy.positions[2], order.prior);
            ++failures;
            continue;
        }
        if (observation == Observation::SeparateClose || observation == Observation::Refusal) {
            if (strategy.entry_fills != 0) {
                std::fprintf(stderr, "%s (%s): FAIL entry fills %d expected 0\n", row, mode, strategy.entry_fills);
                ++failures;
            }
            if (observation == Observation::SeparateClose &&
                (strategy.seed_closed != order.prior || strategy.positions[3] != 0.0)) {
                std::fprintf(stderr, "%s (%s): FAIL separate close %.17g expected %.17g, position %.17g expected 0\n",
                             row, mode, strategy.seed_closed, order.prior, strategy.positions[3]);
                ++failures;
            }
            continue;
        }
        // A missing stop fill cannot establish that no call occurred at its price.
        const double opened = order.buy ? order.quantity : -order.quantity;
        if (strategy.entry_fills != 1 || strategy.entry_opened != opened ||
            strategy.entry_bar_time != 240'000 || strategy.entry_price != fill) {
            std::fprintf(stderr, "%s (%s): FAIL entry fill: %d expected 1, units %.17g expected %.17g,"
                         " bar %lld expected 240000, price %.17g expected %.17g%s\n", row, mode,
                         strategy.entry_fills, strategy.entry_opened, opened,
                         static_cast<long long>(strategy.entry_bar_time), strategy.entry_price, fill,
                         observation == Observation::Fill ? "" : "; fill-price call NOT COMPARED");
            ++failures;
            continue;
        }
        const double seed = std::abs(order.prior);
        const double closed_separately = order.close_seed ? seed : 0.0;
        if (strategy.seed_closed != closed_separately || strategy.entry_closed != seed - closed_separately) {
            std::fprintf(stderr, "%s (%s): NOT COMPARED: seed closed by close %.17g expected %.17g,"
                         " by entry %.17g expected %.17g\n", row, mode, strategy.seed_closed, closed_separately,
                         strategy.entry_closed, seed - closed_separately);
            ++failures;
            continue;
        }
        if (observation == Observation::Fill) continue;
        double first_call = 0.0;
        for (int i = 0; i < strategy.trade_count(); ++i) {
            const auto trade = strategy.get_trade(i);
            if (trade.is_long == order.buy && trade.entry_id == "Entry" && trade.exit_comment == "Margin call" &&
                trade.entry_bar_index == 3 && trade.exit_bar_index == 3 &&
                trade.entry_price == fill && trade.exit_price == fill) {
                first_call = trade.qty;
                break;
            }
        }
        const double want = !magnified && off_call >= 0.0 ? off_call
            : observation == Observation::NoCall ? 0.0 : call_size;
        if (first_call != want) {
            std::fprintf(stderr, "%s (%s): FAIL first call at %.17g on entry bar: %.17g expected %.17g\n",
                         row, mode, fill, first_call, want);
            ++failures;
        }
        if (magnified && clear_fill_bar) {
            double bar_calls = 0.0;
            for (int i = 0; i < strategy.trade_count(); ++i) {
                const auto trade = strategy.get_trade(i);
                if (trade.is_long == order.buy && trade.entry_id == "Entry" &&
                    trade.exit_comment == "Margin call" && trade.exit_bar_index == 3)
                    bar_calls += trade.qty;
            }
            if (bar_calls != 0.0) {
                std::fprintf(stderr, "%s (%s): FAIL margin calls on the fill bar: %.17g expected 0\n",
                             row, mode, bar_calls);
                ++failures;
            }
        }
    }
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}
}  // namespace

int main() {
    for (const bool buy : {true, false}) {
        // Measured on TradingView with owned scripts (2026-12-03)
        check(buy ? "O1 order time long" : "O1 order time short",
              {1500, 0, buy, 2, 14}, {0});
        // Measured on TradingView with owned scripts (2026-12-03)
        check(buy ? "O2 order time into long" : "O2 order time into short",
              {1500, buy ? -1.0 : 1.0, buy, 2, 14}, {0, true});
        // Measured on TradingView with owned scripts (2026-12-03)
        check(buy ? "O3 funded order long" : "O3 funded order short",
              {3000, 0, buy, 2, 14}, {buy ? 2.0 : -2.0});
    }
    // Four contracts at the signal; at 21 they cost 100 more than these funds.
    const double funds = 4100.0;
    // Measured on TradingView with owned scripts (2026-12-03)
    check("D1 fill time long over budget", {funds, 0, true, missing, 21}, {0});
    // Measured on TradingView with owned scripts (2026-12-03)
    check("D2 fill time long covered", {funds, 0, true, missing, 16}, {4});
    // Measured on TradingView with owned scripts (2026-12-03)
    check("D3 fill time reversal keeps short",
          {funds - 200, -1, true, missing, 21, CommissionType::PERCENT, 0, 24}, {-1});
    // Measured on TradingView with owned scripts (2026-12-03)
    check("D4 fill time short over budget", {4000, 0, false, missing, 21}, {0});

    // #1234: the opening fee moves the reversal across a whole contract.
    check("F1 entry bar into long",
          {14700, -5, true, 12, 24, CommissionType::PERCENT, 3}, {8, true, 4});
    // #1234: one fee crosses a whole contract; the other needs the minimum call.
    check("F2 entry bar percent fee",
          {12000, 0, true, 12, 20, CommissionType::PERCENT, 10}, {8, false, 4});
    // #1234
    check("F2 entry bar cash per contract",
          {12000, 0, true, 12, 20, CommissionType::CASH_PER_CONTRACT, 75}, {11, false, 1});
    // #1234: one order fee is shared by the closing and opening sides.
    check("F3 entry bar into short",
          {13050, 12, false, 12, 18, CommissionType::CASH_PER_ORDER, 1000}, {-8, true, 4});
    // #1234: the smaller opening is covered after its fee.
    check("G1 entry bar covered reversal",
          {14700, -5, true, 10, 24, CommissionType::PERCENT, 3}, {10, true});
    // not measured on TradingView; both the reversal rule and the contract rule call here
    check("ovl1 entry bar one contract into long",
          {1500, -1, true, 1, 24, CommissionType::PERCENT, 10}, {0, true, 1});

    // Owned TradingView measurements, 2026-12-04. pv=50; each cash order pays 100.
    // Released funds at 20 = 10050-100 = 9950; 10000 is short by 50. At 19, 9500 fits.
    short_row("T1 separate close rejects short at signal",
              {10050, 1, false, 10, 19, CommissionType::CASH_PER_ORDER, 100, 20, true}, Observation::SeparateClose);
    // Q=floor(12100/1000)-1=11: 11000 fits the close, 12650 does not fit the open.
    short_row("T2 separate close admits short at signal",
              {12200, 1, false, 11, 23, CommissionType::CASH_PER_ORDER, 100, 20, true}, Observation::Fill);
    // Q=floor(11100/1000)-1. After three tickets and the long's gain, sf=11500-(11200-300+150)=450 < m=1150.
    short_row("T3 separate close entry-bar call",
              {11200, 1, false, 10, 23, CommissionType::CASH_PER_ORDER, 100, 20, true}, Observation::Call, 1);
    // Q=floor(13165/1000)-1. sf=14400-(13265-300+200)=1235, in [1200,1500): four.
    short_row("V-qty T3 twelve contracts",
              {13265, 1, false, 12, 24, CommissionType::CASH_PER_ORDER, 100, 20, true}, Observation::Call, 4);

    // The same 1001-long -> 1000-short stop at 19. Fees: 1001 on the seed, 2001 on the turn.
    // Use an exactly representable deficit at 19 so admission and the intrabar check can be seen separately.
    constexpr double delta = 0x1p-21;
    const Order stop{1'003'052 - delta, 1001, false, 1000, 18,
                     CommissionType::CASH_PER_CONTRACT, 1, 20, false, 19};
    const Prints gap{18, 17, 18, 19, 20, 17};  // Low first; the open is already through the stop.
    // At 18 the long loses 100100. sf=900000-(capital-100100-3002)=50+delta < m=900.
    short_row("T4 stop reversal gaps at open", stop, Observation::Call, 1, &gap);

    // A 10-short turned by a 10-long stop at 20 inside the bar, pv=1. The one cash order
    // fee of 20 is split 10 / 10 over the closed and opened units. Funds before the turn's
    // fee are capital-20. The bar runs on to 21, so a later check is not at the fill price.
    // With the magnifier (TradingView class measured 2026-12-05; numbers synthetic) the long
    // pays its own share only, not the short's exit share, on its fill bar:
    // 205-10=195 < 200, one contract is called at the fill.
    // Without the magnifier (TradingView class measured 2026-12-04; numbers synthetic) an
    // inside-bar stop turn takes no call at the fill price on its fill bar.
    const Prints rise{19, 19, 20, 21, 21, 21};
    short_row("Q1 stop turn short by its own fee",
              {225, -10, true, 10, 19, CommissionType::CASH_PER_ORDER, 20, 20, false, 20, 1},
              Observation::Call, 1, &rise, 0);
    // 215-10=205 >= 200: no call at the fill, and with the magnifier none on the fill bar
    // (at 21, 215 >= 210). Counting the short's exit share too would give 195 and 205.
    short_row("Q2 stop turn short only by the exit fee",
              {235, -10, true, 10, 19, CommissionType::CASH_PER_ORDER, 20, 20, false, 20, 1},
              Observation::NoCall, 0, &rise, -1, true);
    // The exit-fee class at pv=50 (fee 1000 split 500 / 500, required 10000, m=1000).
    short_row("V-pv50 Q2 stop turn short only by the exit fee",
              {11750, -10, true, 10, 19, CommissionType::CASH_PER_ORDER, 1000, 20, false, 20},
              Observation::NoCall, 0, &rise, -1, true);
    // And mirrored: a 10-long turned by a 10-short stop at 20 inside the bar.
    const Prints fall{21, 21, 20, 19, 19, 19};
    short_row("V-short Q2 stop turn short only by the exit fee",
              {11750, 10, false, 10, 21, CommissionType::CASH_PER_ORDER, 1000, 20, false, 20},
              Observation::NoCall, 0, &fall, -1, true);

    // Market turn at 20. After the seed fee and the whole turning ticket,
    // sf=10000-(10100-20-220)=140; at Q=11, sf=11000-(11100-20-240)=160. Both < m=1000.
    short_row("T6 market reversal sub-contract call",
              {10100, 1, false, 10, 20, CommissionType::PERCENT, 2}, Observation::Call, 1);
    short_row("V-qty T6 eleven contracts",
              {11100, 1, false, 11, 20, CommissionType::PERCENT, 2}, Observation::Call, 1);
    // Fixed Q=floor(10100/1000)=10. The fill costs 10500, over by 400 < m=1050.
    short_row("T7 fixed short over budget from flat",
              {10100, 0, false, 10, 21, CommissionType::PERCENT, 2}, Observation::Refusal);
    // From flat the gross cost fits. The paid ticket leaves sf=500 < m=1000,
    // or sf=1100 in [1000,1250) at Q=8. Both quantities equal floor(F/1000).
    short_row("T8 short from flat pays entry ticket",
              {10000, 0, false, 10, 20, CommissionType::CASH_PER_ORDER, 500}, Observation::Call, 1);
    short_row("V-qty T8 eight contracts",
              {8000, 0, false, 8, 20, CommissionType::CASH_PER_ORDER, 1100}, Observation::Call, 4);
    // sf/m=1500/1000=1.5. BASE src/source/pine_adapter.cpp:21737 floors units first;
    // :21740 multiplies by four. Thus 4*floor(1.5)=4, not floor(4*1.5)=6.
    short_row("C1 floor shortfall before multiplying",
              {10000, 0, false, 10, 20, CommissionType::PERCENT, 15}, Observation::Call, 4);
    return failures == 0 ? 0 : 1;
}
