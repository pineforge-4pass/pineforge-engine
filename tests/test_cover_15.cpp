// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Prices {
    double open, high, low, close;
};

constexpr Prices level{100, 101, 99, 100};
constexpr Prices rise{100, 106, 99, 105};
constexpr Prices pullback{105, 106, 99, 104};

template<class T, class U>
void expect(const char* field, const T& actual, const U& expected) {
    if (actual == expected) return;
    std::ostringstream message;
    message.precision(17);
    message << field << ": got " << actual << ", expected " << expected;
    throw std::runtime_error(message.str());
}

struct Script final : source::PineStrategyHost {
    using Calls = std::function<void(Script&, int)>;

    explicit Script(Calls body) : calls(std::move(body)) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.commission_value = 0;
        config.slippage = 0;
        config.pyramiding = 10;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
    }

    void buy(const char* id, double units) {
        strategy_entry(id, true, missing, missing, units);
    }

    void close_at(std::uint64_t site, const char* id, const char* comment) {
        strategy_close(id, comment, missing, missing, false, site);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        expect("NOT COMPARED bar index", bar, static_cast<int>(positions.size()));
        positions.push_back(physical_position().signed_units);
        calls(*this, bar);
    }

    void play(std::initializer_list<Prices> prices) {
        std::vector<Bar> bars;
        std::int64_t time = 0;
        for (const auto& p : prices) {
            time += 60'000;
            bars.push_back({p.open, p.high, p.low, p.close, 50, time});
        }
        const int count = static_cast<int>(bars.size());
        run(bars.data(), count);
        if (last_run_status() || !last_error().empty())
            throw std::runtime_error("NOT COMPARED run status " + std::to_string(last_run_status())
                                     + "/0, error '" + last_error() + "'/''");
        expect("NOT COMPARED bars processed", script_bars_processed(), count);
        expect("NOT COMPARED closing calculations", positions.size(), bars.size());
    }

    Calls calls;
    std::vector<double> positions;
};

void successive_close_sites() {
    Script s([](Script& h, int bar) {
        if (bar == 0) h.buy("A", 1);
        if (bar == 1) h.buy("B", 1);
        if (bar == 2) h.buy("C", 1);
        if (bar == 3) h.buy("D", 1);
        // One written strategy.close that names another entry each time has one number. Without a number each
        // entry would have an order of its own.
        if (bar == 4) {
            h.close_at(1, "A", "priorA");
            h.close_at(1, "B", "priorB");
        }
        if (bar == 5) {
            h.close_at(1, "B", "currentB");
            h.close_at(1, "C", "currentC");
            h.close_at(1, "D", "currentD");
        }
    });
    s.play({level, level, level, level, level, level, level});
    // Rule 5: each calculation leaves one sale of one unit.
    expect("units after the two closes", s.positions[6], 2.0);
}

void replacement_after_sale() {
    Script s([](Script& h, int bar) {
        if (bar == 0) h.buy("A", 1);
        if (bar == 1) {
            h.buy("B", 2);
            h.strategy_order("trim", false, 1);
        }
        if (bar == 2) {
            h.strategy_exit("protect-B", "B", 200, missing);
            h.close_at(721, "A", "SITE1_A");
            h.close_at(722, "A", "SITE2_A");
            h.close_at(722, "B", "REJECTED_FULL_B");
        }
    });
    s.play({level, level, rise});
    // Rule 7: the sale already took the first lot.
    expect("NOT COMPARED closed trades after replacement", s.trade_count(), 2);
    const auto second = s.get_trade(1);
    expect("replacement comment", second.exit_comment, "REJECTED_FULL_B");
    expect("replacement units", second.qty, 2.0);
}

void both_close_orders() {
    for (bool cleanup_first : {false, true}) {
        Script s([cleanup_first](Script& h, int bar) {
            if (bar == 0) {
                h.buy("seed", 3);
                h.buy("A", 1);
                h.buy("J", 1);
                h.buy("K", 1);
            }
            if (bar == 1) {
                const auto cleanup = [&] {
                    h.close_at(731, "K", "T1_FIRST_K");
                    h.close_at(731, "J", "T1_SURVIVOR_J");
                };
                const auto other = [&] {
                    h.close_at(732, "A", "T2_FIRST_A");
                    h.close_at(732, "K", "T2_SURVIVOR_K");
                };
                if (cleanup_first) {
                    cleanup();
                    other();
                } else {
                    other();
                    cleanup();
                }
            }
            if (bar == 2) h.strategy_close_all("FLAT_RESET");
        });
        s.play({level, rise, pullback, {104, 105, 98, 99}});
        expect(cleanup_first ? "units with cleanup first" : "units with cleanup last",
               s.positions[2], 4.0);
    }
}

void grouped_close() {
    int before = 0;
    Script s([&before](Script& h, int bar) {
        if (bar == 0) {
            h.buy("F1", 0.6);
            h.buy("A", 0.6);
            h.buy("F2", 1);
        } else if (bar == 1) {
            h.close_at(761, "F1", "SETUP_F1");
            h.close_at(761, "A", "SETUP_A_06");
        } else if (bar == 2) {
            h.buy("A", 0.4);
        } else if (bar == 3) {
            h.close_at(762, "F2", "SETUP_F2");
            h.close_at(762, "A", "SETUP_A_10");
        } else if (bar == 4) {
            h.buy("D", 3);
        } else if (bar == 5) {
            h.strategy_order("setup-trim", false, 1);
            h.buy("D", 1);
        } else if (bar == 6) {
            before = h.trade_count();
            h.close_at(763, "D", "GROUPED_BACKING_D");
        }
    });
    s.play({level, rise, pullback, {104, 105, 98, 100}, level, level, level, level});
    // Rule 15: the older three units come out first.
    expect("NOT COMPARED trades in the grouped close", s.trade_count() - before, 2);
    const auto first = s.get_trade(before);
    const auto second = s.get_trade(before + 1);
    expect("first lot comment", first.exit_comment, "GROUPED_BACKING_D");
    expect("second lot comment", second.exit_comment, first.exit_comment);
    expect("second lot units", second.qty, 1.0);
}
} // namespace

int main() {
    try {
        successive_close_sites();
        replacement_after_sale();
        both_close_orders();
        grouped_close();
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    return 0;
}
