#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"
// A placement-level whole-order rejection never acquires the old position's
// priced exits. An admitted reversal declined at the opening gap still does.
// A short of 850000 from 1.10500 has a standing stop at 1.10510 or a standing
// profit limit at 1.10100, both first met on the last bar. A long of the whole
// equity is called against it. The highest price that this equity carries is the
// equity over the units, both to ten digits:
//   999999.9985 / 906207.52 = 1.10350000020, so 1.103500000
//   999999.9916 / 907852.92 = 1.10150000024, so 1.101500000
//   999999.9921 / 907852.92 = 1.10150000079, so 1.101500001
// The first two are the signal's price itself. As a double the tick price,
// 110350 or 110150 times 0.00001, lies one last bit above it: a tie, rejected at
// placement, and the standing exit stays live. With 0.0005 more the order is
// admitted, and the higher open declines it: that kills the standing exit.
// No row has a margin call. The prices and the capital are made up.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;
namespace {
int passed = 0;
int failed = 0;
#define CHECK(x) do { if (x) ++passed; else { ++failed; \
    std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (false)
const double kNa = std::numeric_limits<double>::quiet_NaN();
enum class Mode { ZeroGapPlacement, AdverseGapPlacement, FillGap, NoReversal };
enum class Leg { Stop, Limit };
Bar bar(int i, double o, double h, double l, double c) {
    Bar b;
    b.timestamp = 1000000LL + i * 900000LL;
    b.open = o; b.high = h; b.low = l; b.close = c; b.volume = 1.0;
    return b;
}
std::vector<Bar> schedule(Mode mode, Leg leg) {
    const bool zero = mode == Mode::ZeroGapPlacement;
    // expectation corrected: the sizes and prices of the old bars -> those below,
    // because the prices are made up.
    return {
        bar(0, 1.10560, 1.10590, 1.10480, 1.10502),
        bar(1, 1.10500, 1.10500, 1.10370, 1.10380),
        zero ? bar(2, 1.10370, 1.10430, 1.10320, 1.10350)
             : bar(2, 1.10180, 1.10220, 1.10120, 1.10150),
        zero ? bar(3, 1.10350, 1.10360, 1.10250, 1.10260)
             : bar(3, 1.10152, 1.10300, 1.10140, 1.10290),
        leg == Leg::Stop ? bar(4, 1.10320, 1.10530, 1.10280, 1.10450)
                         : bar(4, 1.10160, 1.10270, 1.10080, 1.10200),
    };
}
class Probe : public pineforge::source::PineStrategyHost {
    Mode mode_;
    Leg leg_;
public:
    double signal_equity = kNa;
    Probe(Mode mode, Leg leg) : mode_(mode), leg_(leg) {
        initial_capital_ = mode == Mode::ZeroGapPlacement ? 998724.9985
            : mode == Mode::AdverseGapPlacement ? 997024.9916 : 997024.9921;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        margin_long_ = margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
        qty_step_ = 0.01;
        syminfo_.pointvalue = 1.0;
        set_syminfo_mintick(0.00001);
    }
    void on_source_bar(const Bar& b) override {
        if (bar_index_ == 0) {
            strategy_entry("Owned", false, kNa, kNa, 850000.0);
            strategy_exit("Standing", "Owned",
                          leg_ == Leg::Limit ? 1.10100 : kNa,
                          leg_ == Leg::Stop ? 1.10510 : kNa);
        }
        if (bar_index_ == 2) {
            signal_equity = current_equity() + open_profit(b.close);
            if (mode_ != Mode::NoReversal) strategy_entry("Attempt", true);
        }
    }
    const TradeLedger& closed() const { return trades_; }
    double position() const { return signed_position_size(); }
};
bool near(double a, double b, double eps = 1e-8) {
    return std::abs(a - b) < eps;
}
void check(Mode mode, double equity, bool exit_lives, Leg leg = Leg::Stop) {
    const auto input = schedule(mode, leg);
    Probe p(mode, leg);
    p.run(input.data(), static_cast<int>(input.size()));
    CHECK(near(p.signal_equity, equity));
    if (!exit_lives) {
        CHECK(p.closed().empty());
        CHECK(near(p.position(), -850000.0));
        return;
    }
    CHECK(p.closed().size() == 1);
    CHECK(near(p.position(), 0.0));
    if (p.closed().size() != 1) return;
    const auto& t = p.closed()[0];
    CHECK(!t.is_long);
    CHECK(t.entry_id == "Owned");
    CHECK(t.exit_id == "Standing");
    CHECK(near(t.qty, 850000.0));
    CHECK(near(t.entry_price, 1.10500));
    CHECK(near(t.exit_price, leg == Leg::Stop ? 1.10510 : 1.10100));
    CHECK(t.exit_time == input[4].timestamp);
    CHECK(t.exit_comment != "Margin call");
}
}
int main() {
    check(Mode::ZeroGapPlacement, 999999.9985, true);
    check(Mode::AdverseGapPlacement, 999999.9916, true);
    check(Mode::FillGap, 999999.9921, false);
    check(Mode::NoReversal, 999999.9921, true);
    check(Mode::AdverseGapPlacement, 999999.9916, true, Leg::Limit);
    check(Mode::FillGap, 999999.9921, false, Leg::Limit);
    check(Mode::NoReversal, 999999.9921, true, Leg::Limit);
    std::printf("placement rejection bracket ownership: %d passed / %d failed\n",
                passed, failed);
    return failed == 0 ? 0 : 1;
}
