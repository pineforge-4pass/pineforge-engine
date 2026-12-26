#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

// When the daily loss limit closes a position, it withdraws the orders that
// wait at that moment and blocks new ones for the rest of the day. It has no
// say in the next day's orders. Derived, not measured.
namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t hour = 60 * 60'000LL;
constexpr std::int64_t first = 18'267 * 24 * hour;
constexpr char loss_close[] = "Close Position (Max intraday Loss)";

// Six bars of four hours make a day.
class TwoDays final : public source::PineStrategyHost {
public:
    explicit TwoDays(double cap) {
        source::PineStrategyConfig config{};
        config.initial_capital = 100'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = config.margin_short = 100.0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        if (cap > 0.0) set_pine_risk_max_intraday_loss(cap, false);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("first", true);
        if (pine_bar_index() == 5) strategy_close("first", "day end");
        if (pine_bar_index() == 6) {
            strategy_entry("second", true);
            strategy_exit("target", "second", 95, missing);
        }
    }
};

bool check(const char* name, double cap, bool loss) {
    // The first position is bought at 100. The third bar opens at 90.
    const double opens[] = {100, 100, 90, 90, 90, 90, 90, 90, 90, 96};
    Bar bars[10];
    for (int i = 0; i < 10; ++i) {
        bars[i] = {opens[i], opens[i], opens[i], opens[i], 1, first + i * 4 * hour};
    }
    TwoDays host(cap);
    host.run(bars, 10, "240", "240");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.trade_count() < 1) {
        std::fprintf(stderr, "NOT COMPARED %s: status %d, error '%s', %d trades\n", name,
                     host.last_run_status(), host.last_error().c_str(), host.trade_count());
        return false;
    }
    const Trade day_one = host.get_trade(0);
    const int exit = loss ? 2 : 6;
    if (day_one.entry_id != "first" || day_one.entry_bar_index != 1 || day_one.exit_bar_index != exit
        || day_one.exit_price != 90 || day_one.exit_comment != (loss ? loss_close : "day end")) {
        std::fprintf(stderr, "NOT COMPARED %s: first trade %s, bars %d -> %d at %g (%s), expected 1 -> %d at 90\n",
                     name, day_one.entry_id.c_str(), day_one.entry_bar_index, day_one.exit_bar_index,
                     day_one.exit_price, day_one.exit_comment.c_str(), exit);
        return false;
    }
    if (host.trade_count() != 2) {
        std::fprintf(stderr, "FAIL %s: the second day's target did not fill: %d trades, expected 2, position %g\n",
                     name, host.trade_count(), host.live_position_size());
        return false;
    }
    const Trade day_two = host.get_trade(1);
    if (day_two.entry_id != "second" || day_two.exit_id != "target" || day_two.entry_bar_index != 7
        || day_two.entry_price != 90 || day_two.exit_bar_index != 9 || day_two.exit_price != 96) {
        std::fprintf(stderr, "FAIL %s: second trade %s via %s, bars %d@%g -> %d@%g, expected 7@90 -> 9@96\n",
                     name, day_two.entry_id.c_str(), day_two.exit_id.c_str(), day_two.entry_bar_index,
                     day_two.entry_price, day_two.exit_bar_index, day_two.exit_price);
        return false;
    }
    std::printf("PASS %s\n", name);
    return true;
}

// A day's loss counts from its opening, behind the orders that trade there. The first
// position is bought at 80 and stands at 90 in the evening. Its order to close trades at
// 84 as the next day opens: 6 below the evening, and no loss of the new day. So with a
// limit of 5 the second one comes in at 84. At 82 the day has lost 2, at 78 it has lost 6.
bool winner_closed_at_the_open() {
    const double opens[] = {80, 80, 90, 90, 90, 90, 84, 84, 82, 78};
    Bar bars[10];
    for (int i = 0; i < 10; ++i) {
        bars[i] = {opens[i], opens[i], opens[i], opens[i], 1, first + i * 4 * hour};
    }
    TwoDays host(5);
    host.run(bars, 10, "240", "240");
    if (host.last_run_status() != 0 || !host.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED winner closed at the open: status %d, error '%s'\n",
                     host.last_run_status(), host.last_error().c_str());
        return false;
    }
    const struct { const char* id; int in; double bought; int out; double sold; const char* why; } expected[] = {
        {"first", 1, 80, 6, 84, "day end"},
        {"second", 7, 84, 9, 78, loss_close},
    };
    bool same = host.trade_count() == 2;
    if (!same) std::fprintf(stderr, "FAIL winner closed at the open: %d trades, expected 2\n", host.trade_count());
    for (int i = 0; i < host.trade_count(); ++i) {
        const Trade got = host.get_trade(i);
        const auto* want = i < 2 ? &expected[i] : nullptr;
        if (want && got.entry_id == want->id && got.entry_bar_index == want->in && got.entry_price == want->bought
            && got.exit_bar_index == want->out && got.exit_price == want->sold && got.exit_comment == want->why) continue;
        same = false;
        std::fprintf(stderr, "FAIL winner closed at the open: trade %s, bars %d@%g -> %d@%g (%s)\n",
                     got.entry_id.c_str(), got.entry_bar_index, got.entry_price, got.exit_bar_index,
                     got.exit_price, got.exit_comment.c_str());
    }
    if (same) std::printf("PASS winner closed at the open\n");
    return same;
}
} // namespace

int main() {
    int failed = 0;
    if (!check("limit broken on the first day", 5, true)) ++failed;
    if (!check("limit not reached", 50, false)) ++failed;
    if (!check("no limit", 0, false)) ++failed;
    if (!winner_closed_at_the_open()) ++failed;
    return failed != 0;
}
