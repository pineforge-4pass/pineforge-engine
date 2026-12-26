// Two close sites can both trade. Calling one site twice corrects its order.
// A share uses the remaining scope under FIFO and the opening lot under ANY.

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"

using namespace pineforge;

namespace {
int failures = 0;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        ++failures; \
    } \
} while (false)

bool near(double a, double b) { return std::abs(a - b) < 1e-7; }

struct Design {
    bool pooc = true;
    bool different_bars = false;
    bool immediately = false;
    bool any = false;
    bool is_long = true;
    bool explicit_qty = false;
    double quantity = 800000.0;
    double percent = 30.0;
    double step = 0.01;
};

class Probe : public pineforge::source::PineStrategyHost {
public:
    explicit Probe(Design design) : design_(design) {
        initial_capital_ = 10000000;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = design.quantity;
        process_orders_on_close_ = design.pooc;
        close_entries_rule_any_ = design.any;
        commission_value_ = 0.0;
        slippage_ = 0;
        margin_long_ = margin_short_ = 0.0;
        qty_step_ = design.step;
        set_syminfo_mintick(0.00001);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", design_.is_long);
        if (bar_index_ == 2) {
            close("P1");
            if (!design_.different_bars) close("P2");
        }
        if (bar_index_ == 4 && design_.different_bars) close("P2");
        if (bar_index_ == 6) strategy_close_all("rest");
    }

private:
    void close(const char* comment) {
        strategy_close("L", comment,
            design_.explicit_qty ? design_.quantity * 0.3 : kNaN,
            design_.explicit_qty ? kNaN : design_.percent,
            design_.immediately, 1);
    }
    Design design_;
};

std::vector<Bar> bars() {
    std::vector<Bar> result;
    for (int i = 0; i < 9; ++i) {
        result.push_back({1.1, 1.1, 1.1, 1.1, 1.0,
                          1747823400000LL + i * 900000LL});
    }
    return result;
}

void check(Design design, double first, double second, double remainder,
           const char* name) {
    std::printf("%s\n", name);
    Probe probe(design);
    const auto feed = bars();
    // Run the same engine twice: the pass snapshot must not leak across runs.
    for (int run = 0; run < 2; ++run) {
        probe.run(feed.data(), static_cast<int>(feed.size()));
        CHECK(probe.last_error().empty());
        const int count = 1 + (second > 0) + (remainder > 0);
        CHECK(probe.trade_count() == count);
        if (probe.trade_count() != count) {
            std::fprintf(stderr, "NOT COMPARED %s: trades %d/%d\n", name, probe.trade_count(), count);
            continue;
        }
        const Trade& a = probe.get_trade(0);
        CHECK(near(a.qty, first));
        CHECK(a.is_long == design.is_long);
        CHECK(a.exit_comment == (design.different_bars ? "P1" : "P2"));
        const int delay = design.pooc || design.immediately ? 0 : 1;
        CHECK(a.exit_bar_index == 2 + delay);
        if (second > 0) {
            const auto b = probe.get_trade(1);
            CHECK(near(b.qty, second) && b.is_long == design.is_long);
            CHECK(b.exit_comment == "P2");
            CHECK(b.exit_bar_index == 4 + delay);
        }
        if (remainder > 0) {
            const auto rest = probe.get_trade(count - 1);
            CHECK(near(rest.qty, remainder) && rest.is_long == design.is_long);
            CHECK(rest.exit_comment == "rest" && rest.exit_bar_index == (design.pooc ? 6 : 7));
        }
        CHECK(probe.live_position_size() == 0);
    }
}

void check_entry_id_basis(bool any) {
    class MultiProbe : public pineforge::source::PineStrategyHost {
    public:
        explicit MultiProbe(bool any) {
            initial_capital_ = 10000000;
            process_orders_on_close_ = true;
            close_entries_rule_any_ = any;
            pyramiding_ = 2;
            commission_value_ = 0;
            margin_long_ = margin_short_ = 0;
        }
        void on_source_bar(const Bar&) override {
            if (bar_index_ == 0) strategy_entry("A", true, kNaN, kNaN, 100);
            if (bar_index_ == 1) strategy_entry("B", true, kNaN, kNaN, 200);
            if (bar_index_ == 3) {
                strategy_close("B", "P1", kNaN, 30, false, 1);
                strategy_close("missing", "invalid", kNaN, 30, false, 2);
                strategy_close("B", "P2", kNaN, 30, false, 3);
            }
            if (bar_index_ == 6) strategy_close_all();
        }
    } probe(any);
    const auto feed = bars();
    probe.run(feed.data(), static_cast<int>(feed.size()));
    CHECK(probe.last_error().empty());
    double first = 0, second = 0, rest = 0;
    for (int i = 0; i < probe.trade_count(); ++i) {
        const auto& trade = probe.get_trade(i);
        CHECK(trade.exit_comment != "invalid");
        if (trade.exit_comment == "P1") first += trade.qty;
        else if (trade.exit_comment == "P2") second += trade.qty;
        else rest += trade.qty;
        if (any && (trade.exit_comment == "P1" || trade.exit_comment == "P2")) {
            CHECK(trade.entry_id == "B");
        }
    }
    // The rule is recorded on TradingView.
    // Under ANY the second sale puts the first to sleep. At close_all
    // the first claims 60 again, then sleeps when the rest is sold.
    CHECK(near(first, any ? 0 : 60) && near(second, 60) && near(rest, 180));
    CHECK(probe.live_position_size() == (any ? 60 : 0));
}
}  // namespace

int main() {
    for (bool any : {false, true}) {
        for (bool is_long : {false, true}) {
            Design d;
            d.any = any;
            d.is_long = is_long;
            // The rule is recorded on TradingView.
            check(d, 240000, 0, 560000, "one site keeps the last comment");
            d.different_bars = true;
            // The rule is recorded on TradingView.
            if (any) check(d, 240000, 0, 560000, "the exit already took units from this lot");
            else check(d, 240000, 168000, 392000, "share of the balance");
            d.different_bars = false;
            d.immediately = true;
            // The rule is recorded on TradingView.
            check(d, 240000, 0, 560000, "one immediate close after the calculation");
            d.immediately = false;
            d.explicit_qty = true;
            check(d, 240000, 0, 560000, "explicit quantity control");
            d.explicit_qty = false;
            d.percent = 80;
            // The rule is recorded on TradingView.
            check(d, 160000, 0, 640000, "the correction fits the projected balance");
        }
    }
    Design d;
    d.pooc = false;
    // The rule is recorded on TradingView.
    check(d, 240000, 0, 560000, "one corrected close at the next open");
    d.different_bars = true;
    check(d, 240000, 168000, 392000, "FIFO next-open different-bar control");
    d = Design{};
    // expectation corrected: the old sizes -> those below, because the size is made up.
    // 30 percent of 750000.07 are 225000.021, cut to 225000.02.
    d.quantity = 750000.07;
    check(d, 225000.02, 0, 525000.05, "fractional steps");
    d = Design{};
    d.quantity = 3;
    d.step = 1;
    d.percent = 40;
    check(d, 1, 0, 2, "integer-lot floor and minimum remain in force");
    check_entry_id_basis(false);
    check_entry_id_basis(true);
    std::printf("failures: %d\n", failures);
    return failures ? 1 : 0;
}
