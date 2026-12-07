#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t step = 15 * 60 * 1000;

class Host final : public source::PineStrategyHost {
public:
    Host(bool reissue, double target) : reissue_(reissue), target_(target) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig cfg;
        cfg.process_orders_on_close = true;
        cfg.pyramiding = 0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            // Leave an unrelated, unfilled order in the placement history.
            strategy_entry("prior", true, missing, 80);
            break;
        case 1:
            strategy_cancel("prior");
            if (reissue_) {
                strategy_entry("parent", true, missing, 60);
                strategy_exit("bracket", "parent", 64, 40);
            }
            break;
        case 2:
            if (reissue_) strategy_cancel("parent");
            strategy_entry("parent", true, missing, 48);
            strategy_exit("bracket", "parent", target_, 42);
            break;
        }
    }

private:
    bool reissue_;
    double target_;
};

int check(const char* name, bool reissue, double signal_high, double target, int exit_bar) {
    const Bar bars[] = {
        {46, 47, 45, 46, 10, start},
        {46, 49, 45, 48, 10, start + step},
        {48, signal_high, 48, 48, 10, start + 2 * step},
        {48, 52, 47, 51, 10, start + 3 * step},
        {51, 52, 50, 51, 10, start + 4 * step},
    };
    Host host(reissue, target);
    host.run(bars, 5, "15", "15", false);
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.closed_trade_count() != 1) {
        std::printf("NOT COMPARED %s: status %d (want 0), error '%s' (want empty), "
                    "trades %zu (want 1)\n", name, host.last_run_status(),
                    host.last_error().c_str(), host.closed_trade_count());
        return 2;
    }
    const Trade trade = host.get_trade(0);
    const bool ok = trade.entry_id == "parent" && trade.exit_id == "bracket"
        && trade.is_long && trade.qty == 1 && trade.exit_from_bracket && !trade.open_at_end
        && trade.entry_bar_index == 2 && trade.entry_price == 48
        && trade.exit_bar_index == exit_bar && trade.exit_price == target;
    std::printf("%s %s: %s bar %d @ %g -> %s bar %d @ %g "
                "(want parent bar 2 @ 48 -> bracket bar %d @ %g)\n",
                ok ? "PASS" : "FAIL", name, trade.entry_id.c_str(), trade.entry_bar_index,
                trade.entry_price, trade.exit_id.c_str(), trade.exit_bar_index, trade.exit_price,
                exit_bar, target);
    return ok ? 0 : 1;
}
}  // namespace

int main() {
    // No predecessor: bar 2 only trades at 48. Both the buy stop and the
    // sell limit are 48; the protective stop at 42 is never touched.
    if (int rc = check("fresh bracket", false, 48, 48, 2)) return rc;
    // Bar 2's high of 52 preceded the replacement. Its close of 48 opens
    // the entry but cannot sell at 50. Bar 3 trades up through 50.
    if (int rc = check("only an earlier high reached the limit", true, 52, 50, 3)) return rc;
    // Bar 2 never reaches the old stop at 60. After cancellation the new
    // stop and limit are both at its close, so both fills belong to bar 2.
    return check("reissued bracket", true, 48, 48, 2);
}
