#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr int cycles = 3;
constexpr int period = 10;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

std::string tag(const char* name, int bar) {
    return std::string(name) + ";b" + std::to_string(bar);
}

struct Cycle {
    double first_lot = na;
    double after_close = na;
    std::size_t closed = 0;
    int stop_calls = 0;
    bool complete = false;
};

class Strategy final : public source::PineStrategyHost {
public:
    Strategy(bool cash, bool together) : cash_(cash), together_(together) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(cash ? QtyType::CASH : QtyType::FIXED);
        config.default_qty_value = cash ? 175.0 : 1.0;
        config.slippage = cash ? 5 : 0;
        config.commission_value = 0.0;
        config.margin_long = config.margin_short = 100.0;
        config.pyramiding = 2;
        config.close_entries_rule_any = false;
        config.calc_on_order_fills = true;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0 / 64.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void feed() {
        constexpr std::int64_t start = 1704067200000LL;
        const int minutes = cash_ ? 2 : 1;
        std::vector<Bar> bars;
        for (int i = 0; i < (cycles * period + 3) * minutes; ++i)
            bars.push_back({10.0, 10.125, 9.9375, 10.0, 100.0, start + 60000LL * i});
        run(bars.data(), static_cast<int>(bars.size()), "1", cash_ ? "2" : "1", cash_,
            4, MagnifierDistribution::ENDPOINTS);
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i < 0) return;
        if (i != last_bar_) {
            last_bar_ = i;
            calculation_ = 0;
        }
        ++calculation_;
        const int c = i % period;
        if (calculation_ == 2 && cash_ && together_ && c == 4) {
            strategy_exit("Y", "S", na, bar.close / 2, na, na, na, 100, tag("xY", i));
            if (i / period < cycles) ++observations[i / period].stop_calls;
        }
        if (calculation_ != 1) return;

        const auto enter = [&](const char* id, bool buy, double qty, const char* name) {
            strategy_entry(id, buy, na, na, qty, tag(name, i));
        };
        const auto stops = [&](const char* from, double level, const char* a, const char* b) {
            strategy_exit("X_A", from, na, level, na, na, na, 100, tag(a, i), 5);
            strategy_exit("X_B", from, na, level, na, na, na, 100, tag(b, i), 5);
            if (i / period < cycles) observations[i / period].stop_calls += 2;
        };
        if (c == 1) enter("L", true, cash_ ? na : 10.0, "eL");
        if (cash_) {
            if (c == 2 && i / period < cycles)
                observations[i / period].first_lot = live_position_size();
            if (c == 3) enter("S", true, 8, "eS");
            if (c == 4) {
                if (together_) strategy_close("S", tag("cS", i), na, na, false, 1);
                enter("L", false, 12, "eL2");
            }
        } else {
            if (c == 2) strategy_close("L", tag("cL", i), 5, na, false, 1);
            if (c >= 2 && c <= 4) stops("L", bar.close / 2, "xA", "xB");
            if (c == 4) {
                if (together_) {
                    enter("L2", true, 5, "eL2");
                    strategy_close("L", tag("cL2", i), 5, na, false, 2);
                }
                enter("S", false, 10, "eS");
            }
            if (c == 5 && together_) stops("S", bar.close * 1.5, "xA2", "xB2");
        }
        if (c == 7) strategy_close("", tag("z", i));
        if (c == 9 && i / period < cycles) {
            auto& observation = observations[i / period];
            observation.after_close = live_position_size();
            observation.closed = closed_trade_count();
            observation.complete = true;
        }
    }

    std::array<Cycle, cycles> observations{};

private:
    bool cash_, together_;
    int last_bar_ = -1, calculation_ = 0;
};

struct Portion {
    bool is_long;
    std::string entry, exit;
    double qty;
};

template<class Compare>
bool check_cycles(const char* name, const Strategy& strategy, Compare compare) {
    const auto complete = std::count_if(strategy.observations.begin(), strategy.observations.end(),
                                        [](const Cycle& c) { return c.complete; });
    if (!strategy.last_error().empty() || complete != cycles) {
        std::cerr << "NOT COMPARED " << name << ": " << cycles << " complete cycles expected, "
                  << complete << " returned: " << strategy.last_error() << '\n';
        return false;
    }
    bool ok = true;
    std::size_t first = 0;
    for (int i = 0; i < cycles; ++i) {
        const auto& cycle = strategy.observations[i];
        if (cycle.closed < first || cycle.closed > strategy.closed_trade_count()) {
            std::cerr << "NOT COMPARED " << name << ": cycle " << i
                      << " needs closed count in [" << first << ',' << strategy.closed_trade_count()
                      << "], returned " << cycle.closed << '\n';
            return false;
        }
        std::vector<Portion> portions;
        for (; first < cycle.closed; ++first) {
            const auto trade = strategy.get_trade(static_cast<int>(first));
            portions.push_back({trade.is_long, trade.entry_comment, trade.exit_comment, trade.qty});
        }
        if (!compare(cycle, portions, i * period)) {
            std::cerr << "FAIL " << name << ", cycle " << i << '\n';
            for (const auto& p : portions)
                std::cerr << "  " << (p.is_long ? "long " : "short ") << p.entry
                          << " -> " << p.exit << ", " << p.qty << '\n';
            ok = false;
        }
    }
    if (ok) std::cout << "PASS " << name << " (" << cycles << " complete cycles)\n";
    return ok;
}

bool matches(const std::vector<Portion>& actual, const std::vector<Portion>& expected) {
    if (actual.size() != expected.size()) {
        std::cerr << "NOT COMPARED trade map: " << expected.size()
                  << " trades expected, " << actual.size() << " returned\n";
        return false;
    }
    return std::is_permutation(actual.begin(), actual.end(), expected.begin(),
        [](const Portion& a, const Portion& b) {
            return a.is_long == b.is_long && a.entry == b.entry && a.exit == b.exit && a.qty == b.qty;
        });
}

// "reused entry after a FIFO close": TradingView, measured 2026-12-03.
bool cash_reversal(const Strategy& strategy, bool together) {
    return check_cycles(together ? "reused entry after a FIFO close" : "reused entry alone",
        strategy, [=](const Cycle& cycle, const std::vector<Portion>& actual, int i) {
            const double n = cycle.first_lot;
            if (n != 17) {
                std::cerr << "NOT COMPARED cash entry: 17 booked units expected, " << n << " returned\n";
                return false;
            }
            if (together && cycle.stop_calls != 1) {
                std::cerr << "NOT COMPARED second calculation: 1 exit expected, "
                          << cycle.stop_calls << " returned\n";
                return false;
            }
            std::vector<Portion> want;
            if (together) want.push_back({true, tag("eL", i + 1), tag("cS", i + 4), 8});
            want.push_back({true, tag("eL", i + 1), tag("eL2", i + 4), together ? n - 8 : n});
            want.push_back({true, tag("eS", i + 3), tag("eL2", i + 4), 8});
            want.push_back({false, tag("eL2", i + 4), tag("z", i + 7), 12});
            return matches(actual, want) && cycle.after_close == 0.0;
        });
}

// "opposite entry after an add and close": TradingView, measured 2026-12-03.
bool fixed_reversal(const Strategy& strategy, bool together) {
    return check_cycles(together ? "opposite entry after an add and close" : "opposite entry alone",
        strategy, [=](const Cycle& cycle, const std::vector<Portion>& actual, int i) {
            std::vector<Portion> want{{true, tag("eL", i + 1), tag("cL", i + 2), 5}};
            if (together) {
                want.push_back({true, tag("eL", i + 1), tag("cL2", i + 4), 5});
                want.push_back({true, tag("eL2", i + 4), tag("eS", i + 4), 5});
            } else {
                want.push_back({true, tag("eL", i + 1), tag("eS", i + 4), 5});
            }
            want.push_back({false, tag("eS", i + 4), tag("z", i + 7), 10});
            double short_units = 0.0;
            for (const auto& p : actual)
                if (!p.is_long && p.entry == tag("eS", i + 4)) short_units += p.qty;
            if (short_units != 10) {
                std::cerr << "FAIL short entry: 10 units expected, " << short_units << " returned\n";
                return false;
            }
            return matches(actual, want) && cycle.after_close == 0.0;
        });
}

// "reissued stops wait for their level": TradingView, measured 2026-12-03.
bool stops_wait_for_their_level(const Strategy& strategy) {
    return check_cycles("reissued stops wait for their level", strategy,
        [](const Cycle& cycle, const std::vector<Portion>& actual, int i) {
            if (cycle.stop_calls != 8 || actual.empty()) {
                std::cerr << "NOT COMPARED stop exits: 8 calls and at least 1 trade expected, "
                          << cycle.stop_calls << " calls and " << actual.size() << " trades returned\n";
                return false;
            }
            const bool short_traded = std::any_of(actual.begin(), actual.end(), [&](const Portion& p) {
                return !p.is_long && p.entry == tag("eS", i + 4);
            });
            if (!short_traded) {
                std::cerr << "NOT COMPARED stop exits: 1 short entry expected, 0 returned\n";
                return false;
            }
            return std::none_of(actual.begin(), actual.end(), [](const Portion& p) {
                return p.exit.rfind("xA", 0) == 0 || p.exit.rfind("xB", 0) == 0;
            });
        });
}
} // namespace

int main() {
    bool ok = true;
    for (bool together : {false, true}) {
        Strategy cash(true, together);
        cash.feed();
        ok = cash_reversal(cash, together) && ok;
        Strategy fixed(false, together);
        fixed.feed();
        ok = fixed_reversal(fixed, together) && ok;
        if (together) ok = stops_wait_for_their_level(fixed) && ok;
    }
    return ok ? 0 : 1;
}
