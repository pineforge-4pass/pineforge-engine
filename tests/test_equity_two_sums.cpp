#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.01;
int failures = 0;

void expect(const char* name, const char* field, double actual, double wanted,
            std::size_t index = 0) {
    if (actual == wanted) return;
    ++failures;
    std::fprintf(stderr, "%s FAIL %s at %zu: got %.17g, expected %.17g\n",
                 name, field, index, actual, wanted);
}

// Signed units: a negative quantity denotes a short.
struct Close {
    int units;
    double entry, exit;
};

struct Case {
    const char* name;
    double capital;
    std::vector<Close> history;
    int buy;
    double price;
    bool admitted;
    double low = absent;
};

// Derived, not measured. The exact decimal balances all equal the buy cost.
// C1 and C2 are refused at the call: ticks times the tick size comes out above
// the budget for one unit, 22.400000000000002 over 22.399999999999999 and
// 24.830000000000002 over 24.829999999999998. Related recordings, TradingView:
// market orders for the whole equity are refused at such a tie, because the
// price is ticks times the tick size. They used the default size at other
// prices; the orders here name their units.
const Case cases[] = {
    {"A1", 7909, {{-275, 21.74, 22.14}, {-432, 25.76, 25.96}, {184, 19.83, 19.77},
                  {111, 24.88, 25.45}, {363, 20.47, 19.91}, {541, 23.85, 23.50},
                  {-115, 19.87, 19.27}}, 360, 20.67, true},
    {"A2", 5935, {{394, 22.46, 22.21}, {84, 23.38, 23.55}, {602, 20.42, 20.93},
                  {387, 23.80, 24.40}}, 300, 21.30, true},
    {"A3", 7728, {{-347, 22.90, 22.52}, {-169, 23.57, 23.90}, {-389, 22.38, 22.75},
                  {190, 20.12, 19.68}}, 306, 24.76, true},
    {"B1", 7673, {{14, 24.10, 24.57}, {512, 24.08, 23.55}, {119, 23.79, 24.20},
                  {581, 25.47, 25.79}, {-259, 23.87, 24.36}}, 361, 20.82, false},
    {"B2", 7791, {{94, 23.65, 23.12}, {-135, 23.17, 22.74}, {-227, 20.15, 19.70},
                  {-83, 24.61, 25.21}}, 401, 19.58, false},
    {"B3", 10214, {{10, 19.56, 19.20}, {442, 25.53, 24.99}, {-383, 21.29, 21.35},
                   {295, 24.66, 24.96}, {542, 25.74, 25.60}, {-499, 22.92, 22.74},
                   {-318, 24.34, 24.66}}, 442, 22.51, false},
    {"C1", 8207, {{468, 20.52, 20.20}, {-436, 22.87, 22.85}, {-81, 24.34, 24.04},
                  {273, 22.35, 21.82}, {-289, 22.69, 22.32}, {-355, 20.57, 20.79}},
                  356, 22.40, false},
    {"C2", 11156, {{509, 20.75, 21.06}, {-478, 25.86, 26.02}, {181, 19.72, 20.14},
                   {-361, 20.76, 20.59}, {503, 21.34, 20.94}}, 450, 24.83, false},
    {"C3", 6340, {{477, 19.20, 19.36}, {250, 24.52, 24.80}, {370, 24.72, 24.59},
                  {-409, 24.71, 24.49}, {390, 25.38, 25.88}}, 320, 21.01, true, 20.91},
};

class Book : public source::PineStrategyHost {
public:
    Book(double capital, double fee = 0.0, int lots = 1, double margin = 100) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = margin;
        config.pyramiding = lots;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 1);
    }

    // Walk the entry and exit opens with real orders. The final flat
    // calculation sees both the trade list and the account updated.
    void record(Close row, std::size_t index) {
        if (index % 2 == 0)
            strategy_order("prior", row.units > 0, std::abs(row.units));
        else
            strategy_close("prior");
    }

    bool play(const char* name, std::vector<Bar> bars) {
        for (std::size_t i = 0; i < bars.size(); ++i)
            bars[i].timestamp = static_cast<std::int64_t>(i + 1) * 60000;
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        if (!last_run_status() && last_error().empty() && seen == bars.size()) return true;
        ++failures;
        std::fprintf(stderr, "%s NOT COMPARED: status %d expected 0, error '%s' expected '', "
                     "bars %zu expected %zu\n", name, last_run_status(), last_error().c_str(),
                     seen, bars.size());
        return false;
    }

    double balance() const { return BacktestEngine::current_equity(); }
    double realized() const { return BacktestEngine::net_profit(); }
    double gains() const { return gross_profit_sum_; }
    double losses() const { return gross_loss_sum_; }
    double position() const { return signed_position_size(); }
    const TradeLedger& rows() const { return trades_; }
    std::size_t seen = 0;
};

Bar level(double price) { return {price, price, price, price, 1, 0}; }

std::vector<Bar> history_bars(const std::vector<Close>& history) {
    std::vector<Bar> bars{level(history.front().entry)};
    for (const auto& row : history) {
        bars.push_back(level(row.entry));
        bars.push_back(level(row.exit));
    }
    return bars;
}

// The historical lots can exceed the intervening cash balance. Replay
// them without margin, then use the observed flat equity as the capital
// of the full-margin buy. Both runs settle through the strategy host.
class Replay final : public Book {
public:
    explicit Replay(const Case& row, double fee = 0)
        : Book(row.capital + 2 * fee * row.history.size(), fee, 1, 0), spec(row) {}
    void on_source_bar(const Bar&) override {
        const auto i = seen++;
        if (i / 2 < spec.history.size()) record(spec.history[i / 2], i);
    }
    const Case& spec;
    double reported() const { return equity_curve_.empty() ? absent : equity_curve_.back().equity; }
};

class Buy final : public Book {
public:
    Buy(const Case& row, double capital) : Book(capital), spec(row) {}
    void on_source_bar(const Bar&) override {
        if (seen++ != 0) return;
        before = position();
        funds = balance();
        strategy_entry("buy", true, absent, absent, spec.buy);
        pending = pending_order_count();
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.opened_units != 0) {
            ++opens;
            opened = event.opened_units;
            bar = event.interval_index();
            price = event.resolved_price;
        }
    }
    const Case& spec;
    double before = absent, funds = absent, opened = 0, price = absent;
    int pending = -1, opens = 0, bar = -1;
};

void check_buy(const Case& row) {
    Replay replay(row);
    if (!replay.play(row.name, history_bars(row.history))) return;
    if (replay.rows().size() != row.history.size() || replay.position() != 0) {
        ++failures;
        std::fprintf(stderr, "%s NOT COMPARED: history %zu/%zu held %g/0\n",
                     row.name, replay.rows().size(), row.history.size(), replay.position());
        return;
    }
    Buy book(row, replay.balance());
    auto fill = level(row.price);
    const bool call = std::isfinite(row.low);
    if (call) fill.low = fill.close = row.low;
    if (!book.play(row.name, {level(row.price), fill})) return;
    expect(row.name, "position before buy", book.before, 0);
    expect(row.name, "pending after call", book.pending, row.admitted);
    expect(row.name, "opening fills", book.opens, row.admitted);
    expect(row.name, "units filled", book.opened, row.admitted ? row.buy : 0);
    if (row.admitted) {
        expect(row.name, "fill bar", book.bar, 1);
        expect(row.name, "fill price", book.price, row.price);
    }
    expect(row.name, "held", book.position(), row.admitted ? row.buy - call : 0);
    const std::size_t wanted = call;
    if (book.rows().size() != wanted) {
        ++failures;
        std::fprintf(stderr, "%s FAIL closes %zu expected %zu; margin details NOT COMPARED\n",
                     row.name, book.rows().size(), wanted);
    } else if (call) {
        const auto close = book.rows().back();
        expect(row.name, "liquidation", close.close_cause == execution::CloseCause::Liquidation, 1);
        expect(row.name, "called units", close.qty, 1);
        expect(row.name, "call price", close.exit_price, row.low);
        expect(row.name, "call bar", close.exit_bar_index, 1);
    }
    if (book.pending != row.admitted || book.opens != row.admitted)
        std::fprintf(stderr, "%s equity %.17g, cost %.17g\n", row.name, book.funds,
                     std::round(row.price * 100) * row.buy / 100);
}

void check_commission() {
    const auto& row = cases[0];
    constexpr double fee = 0.125;
    Replay book(row, fee);
    if (!book.play("D1", history_bars(row.history))) return;
    double gains = 0, losses = 0;
    for (const auto& trade : row.history) {
        const double entry = std::round(trade.entry * 100) * tick;
        const double exit = std::round(trade.exit * 100) * tick;
        const double pnl = (exit - entry) * trade.units - fee - fee;
        (pnl > 0 ? gains : losses) += pnl;
    }
    const double capital = row.capital + 2 * fee * row.history.size();
    expect("D1", "commissioned trades", book.rows().size(), row.history.size());
    expect("D1", "net", book.realized(), gains + losses);
    expect("D1", "flat equity", book.balance(), capital + (gains + losses));
    expect("D1", "equity point", book.reported(), capital + (gains + losses));
}

class Split final : public Book {
public:
    Split() : Book(1000, 0, 2) {}
    void on_source_bar(const Bar&) override {
        // The second child closes two units of the first lot, leaving
        // one unit of that lot and both units of the second for the next child.
        const auto i = seen++;
        if (i < 2) record({1, 0.01, 0.04}, i);
        if (i == 2) strategy_entry("Z", true, absent, absent, 3);
        if (i == 3) strategy_entry("A", true, absent, absent, 2);
        if (i == 4) strategy_exit("exit", "", 20.10, absent);
    }
};

void check_split() {
    Split book;
    auto hit = level(20.09);
    hit.high = 20.10;
    if (!book.play("D2", {level(.01), level(.01), level(.04), level(20), level(20.09),
                          hit, level(20.09)})) return;
    const auto& rows = book.rows();
    if (rows.size() != 4) {
        ++failures;
        std::fprintf(stderr, "D2 NOT COMPARED: %zu rows expected 4 after split\n", rows.size());
        return;
    }
    expect("D2", "first slice", rows[1].qty, 2);
    expect("D2", "second slice", rows[2].qty, 1);
    expect("D2", "last slice", rows[3].qty, 2);
    double gains = 0, losses = 0;
    for (const auto& row : rows) (row.pnl > 0 ? gains : losses) += row.pnl;
    expect("D2", "gains", book.gains(), gains);
    expect("D2", "losses", book.losses(), losses);
    expect("D2", "net", book.realized(), gains + losses);
    expect("D2", "balance", book.balance(), 1000 + (gains + losses));
}

struct Reading {
    Close trade;
    double two_sums;
    double printed = absent;
};

// Measured on TradingView (2026-12-12), our own script: every printed flat equity.
constexpr Reading readings[] = {
    {{3, 12.61, 12.66}, 1000000.15},
    {{3, 12.61, 12.66}, 1000000.3},
    {{-78988, 12.66, 12.64}, 1001580.0599999999, 1001580.0599999999},
    {{6, 12.67, 12.65}, 1001579.94},
    {{-79176, 12.65, 12.65}, 1001579.94, 1001579.94},
    {{19, 12.63, 12.65}, 1001580.32},
    {{19, 12.63, 12.65}, 1001580.7},
    {{-996, 12.65, 12.67}, 1001560.7799999999},
    {{-78180, 12.65, 12.67}, 999997.18, 999997.18},
    {{38, 12.73, 12.78}, 999999.08},
    {{-1704, 12.78, 12.82}, 999930.92},
    {{-76482, 12.78, 12.81}, 997636.4600000001, 997636.4600000001},
    {{38, 12.81, 12.77}, 997634.9400000001},
    {{38, 12.81, 12.77}, 997633.42},
    {{-1460, 12.77, 12.80}, 997589.62},
    {{-76663, 12.77, 12.76}, 998356.25, 998356.25},
    {{78, 12.84, 12.90}, 998360.93},
    {{-1432, 12.90, 12.93}, 998317.9700000001},
    {{-75960, 12.90, 12.91}, 997558.37, 997558.37},
    {{116, 12.82, 12.79}, 997554.89},
    {{116, 12.82, 12.79}, 997551.41},
    {{-968, 12.79, 12.81}, 997532.05},
    {{-77026, 12.79, 12.80}, 996761.79, 996761.79},
    {{232, 12.80, 12.76}, 996752.51},
    {{-484, 12.76, 12.77}, 996747.67},
    {{-77631, 12.76, 12.77}, 995971.3600000001, 995971.3600000001},
    {{-3, 12.76, 12.72}, 995971.4800000001},
    {{-3, 12.76, 12.72}, 995971.6000000001},
    {{78299, 12.72, 12.80}, 1002235.5200000001, 1002235.5200000001},
    {{-6, 12.84, 12.83}, 1002235.5800000001},
    {{78116, 12.83, 12.85}, 1003797.9, 1003797.9},
    {{-19, 12.87, 12.86}, 1003798.0900000001},
    {{-19, 12.87, 12.86}, 1003798.28},
    {{78055, 12.86, 12.89}, 1006139.9300000002, 1006139.9300000002},
    {{-38, 12.91, 12.86}, 1006141.8300000002},
    {{78238, 12.86, 12.86}, 1006141.8300000002, 1006141.8300000002},
    {{-39, 12.84, 12.82}, 1006142.6100000001},
    {{-39, 12.84, 12.82}, 1006143.3900000001},
    {{78482, 12.82, 12.86}, 1009282.67, 1009282.67},
    {{-78, 12.87, 12.86}, 1009283.4500000001},
    {{78482, 12.86, 12.88}, 1010853.0900000002, 1010853.0900000002},
    {{-118, 12.85, 12.85}, 1010853.0900000002},
    {{-118, 12.85, 12.85}, 1010853.0900000002},
    {{78665, 12.85, 12.82}, 1008493.1400000002, 1008493.1400000002},
    {{-234, 12.83, 12.78}, 1008504.8400000002},
    {{78850, 12.78, 12.80}, 1010081.8400000002, 1010081.8400000002},
    {{3, 12.78, 12.79}, 1010081.8700000002},
    {{3, 12.78, 12.79}, 1010081.9000000003},
    {{-984, 12.79, 12.81}, 1010062.2200000002},
    {{-77990, 12.79, 12.80}, 1009282.3200000002, 1009282.3200000002},
    {{6, 12.79, 12.83}, 1009282.5600000002},
    {{-78665, 12.83, 12.82}, 1010069.2100000002, 1010069.2100000002},
    {{19, 12.87, 13.14}, 1010074.3400000002},
    {{19, 12.87, 13.01}, 1010077.0000000002, 1010077.0000000002},
    {{38, 12.96, 13.04}, 1010080.0400000002},
    {{-2836, 13.04, 13.10}, 1009909.8800000002},
    {{-74624, 13.04, 13.05}, 1009163.6400000002, 1009163.6400000002},
    {{38, 13.03, 13.02}, 1009163.2600000002},
    {{38, 13.03, 13.02}, 1009162.8800000002},
    {{-77508, 13.02, 12.97}, 1013038.2800000001, 1013038.2800000001},
    {{78, 12.98, 12.93}, 1013034.3800000001},
    {{-480, 12.93, 12.94}, 1013029.5800000002},
    {{-77867, 12.93, 12.93}, 1013029.5800000002, 1013029.5800000002},
    {{117, 12.94, 12.94}, 1013029.5800000002},
    {{117, 12.94, 12.94}, 1013029.5800000002},
    {{-240, 12.94, 12.95}, 1013027.1800000002},
    {{-240, 12.94, 12.97}, 1013019.9800000001},
    {{-77746, 12.94, 12.97}, 1010687.6000000001, 1010687.6000000001},
    {{232, 12.97, 12.96}, 1010685.28},
    {{-77805, 12.96, 12.95}, 1011463.3300000001, 1011463.3300000001},
    {{-3, 13.02, 12.93}, 1011463.6000000001},
    {{-3, 13.02, 12.93}, 1011463.87},
    {{78226, 12.93, 12.95}, 1013028.3900000001, 1013028.3900000001},
    {{-6, 12.97, 13.03}, 1013028.0300000001},
    {{77745, 13.03, 13.02}, 1012250.5800000001, 1012250.5800000001},
    {{-19, 13.02, 13.06}, 1012249.8200000001},
    {{-19, 13.02, 13.05}, 1012249.25, 1012249.25},
    {{-38, 13.01, 12.99}, 1012250.01},
    {{77925, 12.99, 12.96}, 1009912.2600000001, 1009912.2600000001},
    {{-38, 12.96, 12.95}, 1009912.6400000001},
    {{-38, 12.96, 12.95}, 1009913.02},
    {{77985, 12.95, 12.94}, 1009133.1699999999, 1009133.1699999999},
    {{-78, 12.91, 12.93}, 1009131.61},
    {{78045, 12.93, 12.99}, 1013814.3099999999, 1013814.3099999999},
    {{-116, 13.05, 13.02}, 1013817.79},
    {{-116, 13.05, 13.02}, 1013821.27},
    {{77806, 13.02, 13.05}, 1016155.4500000001, 1016155.4500000001},
    {{-232, 13.07, 13.11}, 1016146.17},
    {{77509, 13.11, 13.15}, 1019246.5300000001, 1019246.5300000001},
    {{3, 13.17, 13.20}, 1019246.6200000001},
    {{3, 13.17, 13.20}, 1019246.7100000002},
    {{-464, 13.20, 13.21}, 1019242.0700000002},
    {{-76751, 13.20, 13.17}, 1021544.6000000002, 1021544.6000000002},
    {{6, 13.17, 13.16}, 1021544.5400000003},
    {{-1408, 13.16, 13.19}, 1021502.3000000003},
    {{-76216, 13.16, 13.25}, 1014642.8600000002, 1014642.8600000002},
    {{19, 13.31, 13.47}, 1014645.9000000003},
    {{19, 13.31, 13.47}, 1014648.9400000003},
    {{-3112, 13.47, 13.54}, 1014431.1000000002},
    {{-72214, 13.47, 13.51}, 1011542.5400000003, 1011542.5400000003},
    {{36, 13.44, 13.44}, 1011542.5400000003},
    {{-1784, 13.44, 13.48}, 1011471.1800000003},
    {{-73479, 13.44, 13.43}, 1012205.9700000003, 1012205.9700000003},
    {{37, 13.41, 13.43}, 1012206.7100000003},
    {{37, 13.41, 13.43}, 1012207.4500000003},
    {{-220, 13.43, 13.44}, 1012205.2500000002},
    {{-75093, 13.43, 13.43}, 1012205.2500000002, 1012205.2500000002},
    {{74, 13.44, 13.44}, 1012205.2500000002},
    {{-220, 13.44, 13.44}, 1012205.2500000002},
    {{-232, 13.44, 13.46}, 1012200.6100000003},
    {{-74916, 13.44, 13.44}, 1012200.6100000003, 1012200.6100000003},
    {{112, 13.46, 13.46}, 1012200.6100000003},
    {{112, 13.46, 13.46}, 1012200.6100000003},
    {{-888, 13.46, 13.48}, 1012182.8500000003},
    {{-74312, 13.46, 13.52}, 1007724.1300000004, 1007724.1300000004},
    {{224, 13.53, 13.73}, 1007768.9300000004},
    {{-4244, 13.73, 13.83}, 1007344.5300000004},
    {{-69155, 13.73, 13.91}, 994896.6300000004, 994896.6300000004},
    {{-3, 13.94, 13.97}, 994896.5400000004},
    {{-3, 13.94, 13.97}, 994896.4500000004},
    {{71216, 13.97, 13.95}, 993472.1300000005, 993472.1300000005},
    {{-6, 13.94, 13.98}, 993471.8900000005},
    {{71063, 13.98, 13.96}, 992050.6300000005, 992050.6300000005},
    {{-17, 14.03, 14.09}, 992049.6100000005},
    {{-17, 14.03, 14.09}, 992048.5900000004},
    {{70358, 14.09, 14.13}, 994862.9100000005, 994862.9100000005},
    {{-34, 14.15, 14.16}, 994862.5700000005},
    {{70209, 14.16, 14.20}, 997670.9300000006, 997670.9300000006},
    {{-35, 14.14, 14.39}, 997662.1800000006},
    {{-35, 14.14, 14.39}, 997653.4300000006},
    {{69329, 14.39, 14.41}, 999040.0100000006, 999040.0100000006},
    {{-68, 14.28, 14.35}, 999035.2500000006},
    {{69619, 14.35, 14.30}, 995554.3000000006, 995554.3000000006},
    {{-104, 14.31, 14.40}, 995544.9400000006},
    {{-104, 14.31, 14.40}, 995535.5800000007},
    {{69134, 14.40, 14.40}, 995535.5800000007, 995535.5800000007},
    {{-206, 14.36, 14.33}, 995541.7600000007},
    {{69472, 14.33, 14.30}, 993457.6000000007, 993457.6000000007},
    {{3, 14.32, 14.36}, 993457.7200000007},
    {{3, 14.32, 14.36}, 993457.8400000007},
    {{-69182, 14.36, 14.27}, 999684.2200000007, 999684.2200000007},
    {{6, 14.22, 14.27}, 999684.5200000007, 999684.5200000007},
    {{17, 14.27, 14.27}, 999684.5200000007},
    {{17, 14.27, 14.27}, 999684.5200000007},
    {{-1560, 14.27, 14.31}, 999622.1200000007},
    {{-68494, 14.27, 14.26}, 1000307.0600000008, 1000307.0600000008},
    {{34, 14.28, 14.27}, 1000306.7200000007},
    {{-3512, 14.27, 14.36}, 999990.6400000007},
    {{-66586, 14.27, 14.32}, 996661.3400000007, 996661.3400000007},
    {{34, 14.37, 14.37}, 996661.3400000007},
};

class History final : public Book {
public:
    History() : Book(1000000, 0, 1, 0) {}
    void on_source_bar(const Bar&) override {
        const auto i = seen++;
        const auto index = i / 2;
        if (index && i % 2 == 0) {
            const auto& row = readings[index - 1];
            expect("D3", "flat", position(), 0, index);
            expect("D3", "two sums", balance(), row.two_sums, index);
            if (std::isfinite(row.printed)) {
                ++printed;
                expect("D3", "printed flat equity", balance(), row.printed, index);
            }
        }
        if (index < std::size(readings)) record(readings[index].trade, i);
    }
    std::size_t printed = 0;
};

void check_history() {
    static_assert(std::size(readings) == 150);
    History book;
    std::vector<Close> history;
    for (const auto& row : readings) history.push_back(row.trade);
    if (!book.play("D3", history_bars(history))) return;
    expect("D3", "recorded closes", book.rows().size(), std::size(readings));
    expect("D3", "printed readings", book.printed, 52);
}

// Measured on TradingView (2026-12-12), our own script.
class TwoLots final : public Book {
public:
    TwoLots() : Book(1000, 0, 2) { set_syminfo_mintick(0.25); }

    void on_source_bar(const Bar& bar) override {
        const auto index = seen++;
        if (index == 0) strategy_entry("first", true, absent, absent, 3);
        if (index == 1) strategy_entry("second", true, absent, absent, 2);
        if (index == 2) {
            lots = native_open_lots(bar.close);
            marked = native_marked_equity(bar.close);
            open = open_profit(bar.close);
        }
    }

    std::vector<NativeOpenLot> lots;
    double marked = absent, open = absent;
};

void check_open_lots() {
    TwoLots book;
    const Bar second{101.75, 102.00, 101.75, 102.00, 1, 0};
    if (!book.play("open lots", {level(100.25), level(100.25), second, level(102)})) return;
    if (book.lots.size() != 2) {
        ++failures;
        std::fprintf(stderr, "open lots NOT COMPARED: %zu lots expected 2\n", book.lots.size());
        return;
    }
    // Rounding the average entry to the tick would give 6.25.
    constexpr double first = 3 * (102.00 - 100.25);
    constexpr double last = 2 * (102.00 - 101.75);
    expect("open lots", "first profit", book.lots[0].unrealized_pnl, first);
    expect("open lots", "second profit", book.lots[1].unrealized_pnl, last);
    // The recorded runs show one open profit from the average entry.
    // The average stays in double precision until the reported result.
    constexpr double average = (3 * 100.25 + 2 * 101.75) / 5;
    expect("open lots", "open profit", book.open, (102 - average) * 5);
    expect("open lots", "reported open profit", static_cast<float>(book.open),
           static_cast<float>((102 - average) * 5));
    expect("open lots", "marked equity", book.marked, 1000 + (102 - average) * 5);
}

// Derived: round(1e-11 / 1e-8) is zero. A thousand such steps buy
// the smallest size and pay the whole ticket.
class OneStep final : public Book {
public:
    OneStep() : Book(1000, 1.5) { set_syminfo_metadata("qty_step", 1e-11); }

    void on_source_bar(const Bar& bar) override {
        if (seen++ == 0) {
            strategy_order("Q", false, 1e-11);
            return;
        }
        const auto lots = native_open_lots(bar.close).size();
        if (seen == 2) {
            expect("one step", "position", position(), 0);
            expect("one step", "open lots", lots, 0);
            expect("one step", "net profit", net_profit(), 0);
            expect("one step", "equity", current_equity(), 1000);
            strategy_order("Q", false, 1e-8);
            return;
        }
        if (position() != -1e-8 || lots != 1) {
            ++failures;
            std::fprintf(stderr, "ticket NOT COMPARED: position %.17g expected -1e-8, "
                         "lots %zu expected 1\n", position(), lots);
            return;
        }
        expect("ticket", "lot fee", open_trade_commission(0), 1.5);
        expect("ticket", "net profit", net_profit(), -1.5);
        expect("ticket", "equity at entry price", current_equity(), 998.5);
    }
};
} // namespace

int main() {
    for (const auto& row : cases) check_buy(row);
    check_commission();
    check_split();
    check_history();
    check_open_lots();
    OneStep book;
    book.play("one step", {level(100), level(100), level(100)});
    return failures != 0;
}
