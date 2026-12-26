#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

#define pending_orders_ source_pending_view()

// A carried POOC short beside a competing pending entry-like order. As on
// TradingView the short's calls are taken on the bar's path before the script
// whether an entry is parked beside it or not: every parked variant below books
// the rows of its unparked control.
// A carried short's completed adverse-path liquidation is visible to the
// process_orders_on_close script, before a close or reversal sizes its order.
// Timestamps, quantities and prices are made up; the money of the two calls is
// worked out at the head of test_carried_pooc_short_margin_state_l4a.cpp, which
// has the same bars.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>
#include <initializer_list>

using namespace pineforge;
namespace {
constexpr double qnan = std::numeric_limits<double>::quiet_NaN();
int passed = 0, failed = 0;
#define CHECK(x) do { if (x) ++passed; else { ++failed; std::printf("FAIL %d %s\n", __LINE__, #x); } } while (0)
bool near(double a, double b) { return std::abs(a - b) < 1e-8; }

enum class Action { HOLD, REVERSE, HALF };
class CarriedShort : public pineforge::source::PineStrategyHost {
public:
    Action action;
    bool trail = false;
    bool parked_entry = false;
    double first_view = qnan, second_view = qnan, final_view = qnan;
    std::size_t second_closed = 0;
    explicit CarriedShort(Action value, double capital = 401000.0, double price_scale = 1.0)
        : action(value) {
        initial_capital_ = capital * price_scale;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01 * price_scale;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("S", false, qnan, qnan, 10.0);
        if (bar_index_ == 1) first_view = signed_position_size();
        if (bar_index_ == 2) {
            second_view = signed_position_size();
            second_closed = trades_.size();
            if (action == Action::REVERSE) strategy_entry("L", true, qnan, qnan, 2.0);
            if (action == Action::HALF) strategy_close("S", "half", qnan, 50.0);
        }
        if (trail) strategy_exit("Trail", "S", qnan, qnan, 1000.0, 1000.0);
        if (parked_entry && bar_index_ == 0) strategy_entry("Parked", true, 1.0, qnan, 0.001);
        if (bar_index_ == 3) { final_view = signed_position_size(); strategy_close_all(); }
    }
    const TradeLedger& rows() const { return trades_; }
};

const std::vector<Bar> bars = {
    {40080.00, 40150.00, 40000.00, 40000.00, 1, 1000},
    {40000.00, 40100.00, 39995.00, 40090.00, 1, 2000},
    {40100.00, 40300.00, 40090.00, 40200.00, 1, 3000},
    {40200.00, 40250.00, 40150.00, 40160.00, 1, 4000},
};

} // namespace

struct Variant : CarriedShort {
    int parked_bar; bool cancel_at2;
    Variant(int pb, bool c2) : CarriedShort(Action::HOLD), parked_bar(pb), cancel_at2(c2) {}
    void on_source_bar(const Bar&) override {
        if (bar_index_ == parked_bar) strategy_entry("Parked", true, 1.0, qnan, 0.001);
        if (cancel_at2 && bar_index_ == 2) strategy_cancel("Parked");
        if (bar_index_ == 0) strategy_entry("S", false, qnan, qnan, 10.0);
        if (bar_index_ == 1) first_view = signed_position_size();
        if (bar_index_ == 2) { second_view = signed_position_size(); second_closed = trades_.size(); }
        if (bar_index_ == 3) { final_view = signed_position_size(); strategy_close_all(); }
    }
};

struct RowLiteral { const char* exit_id; long long exit_time; double qty; double price; };

static void expect(const char* tag, CarriedShort& e, double first, double second, double final_view,
                   std::initializer_list<RowLiteral> rows) {
    std::printf("%s\n", tag);
    CHECK(near(e.first_view, first));
    CHECK(near(e.second_view, second));
    CHECK(near(e.final_view, final_view));
    CHECK(e.rows().size() == rows.size());
    std::size_t i = 0;
    for (const auto& r : rows) {
        if (i >= e.rows().size()) break;
        const auto& t = e.rows()[i++];
        CHECK(t.exit_id == r.exit_id);
        CHECK(static_cast<long long>(t.exit_time) == r.exit_time);
        CHECK(near(t.qty, r.qty));
        CHECK(std::abs(t.exit_price - r.price) < 1e-2);
    }
}

int main() {
    // expectation corrected: the sizes and prices of the old bars -> those below, because the prices are
    // made up.
    { CarriedShort e(Action::REVERSE); e.run(bars.data(), static_cast<int>(bars.size())); expect("reverse, no parked", e, -9.90028, -9.80488, 2.00000, {{"Close position order", 2000, 0.09972, 40100.00}, {"Close position order", 3000, 0.09540, 40300.00}, {"L", 3000, 9.80488, 40200.00}, {"Close position order", 4000, 2.00000, 40160.00}}); }
    { CarriedShort e(Action::REVERSE); e.parked_entry = true; e.run(bars.data(), static_cast<int>(bars.size())); expect("reverse, parked@0 (fixture)", e, -9.90028, -9.80488, 2.00000, {{"Close position order", 2000, 0.09972, 40100.00}, {"Close position order", 3000, 0.09540, 40300.00}, {"L", 3000, 9.80488, 40200.00}, {"Close position order", 4000, 2.00000, 40160.00}}); }
    { Variant e(0, false); e.run(bars.data(), static_cast<int>(bars.size())); expect("hold, parked@0", e, -9.90028, -9.80488, -9.80488, {{"Close position order", 2000, 0.09972, 40100.00}, {"Close position order", 3000, 0.09540, 40300.00}, {"Close position order", 4000, 9.80488, 40160.00}}); }
    { Variant e(1, false); e.run(bars.data(), static_cast<int>(bars.size())); expect("hold, parked@1 (after bar1 slice)", e, -9.90028, -9.80488, -9.80488, {{"Close position order", 2000, 0.09972, 40100.00}, {"Close position order", 3000, 0.09540, 40300.00}, {"Close position order", 4000, 9.80488, 40160.00}}); }
    { Variant e(0, true); e.run(bars.data(), static_cast<int>(bars.size())); expect("hold, parked@0, cancel@2", e, -9.90028, -9.80488, -9.80488, {{"Close position order", 2000, 0.09972, 40100.00}, {"Close position order", 3000, 0.09540, 40300.00}, {"Close position order", 4000, 9.80488, 40160.00}}); }
    { Variant e(2, false); e.run(bars.data(), static_cast<int>(bars.size())); expect("hold, parked@2", e, -9.90028, -9.80488, -9.80488, {{"Close position order", 2000, 0.09972, 40100.00}, {"Close position order", 3000, 0.09540, 40300.00}, {"Close position order", 4000, 9.80488, 40160.00}}); }
    { Variant e(9, false); e.run(bars.data(), static_cast<int>(bars.size())); expect("hold, never parked", e, -9.90028, -9.80488, -9.80488, {{"Close position order", 2000, 0.09972, 40100.00}, {"Close position order", 3000, 0.09540, 40300.00}, {"Close position order", 4000, 9.80488, 40160.00}}); }
    std::printf("test_l9a_carried_pooc_competing_checkpoint: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
