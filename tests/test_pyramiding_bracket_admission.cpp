// A filled bracket spends the opening it was armed for. FIFO can close a
// different trade, leaving two physical lots for one occupied pyramiding slot.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.01;
constexpr double ticks = 50000.0;
constexpr double distance = tick * ticks;
constexpr std::int64_t start = 1704067200000;
constexpr std::int64_t hour = 3600000;

void require(bool condition, const std::string& reason) {
    if (!condition) throw std::runtime_error(reason);
}

bool near(double got, double want) {
    return std::abs(got - want) < 1e-9;
}

class Host : public source::PineStrategyHost {
public:
    Host(int cap, bool any, double step, double capital) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 10.0;
        config.pyramiding = cap;
        config.close_entries_rule_any = any;
        configure_pine_strategy(config);
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", step);
    }

    void replay(const std::vector<Bar>& bars) {
        run(bars.data(), static_cast<int>(bars.size()), "60", "60");
        require(last_error().empty(), last_error());
    }

protected:
    void tick_exit(const std::string& entry) {
        strategy_exit("Long exit", entry, na, na, na, na, na, 100.0, "", na, "", ticks, ticks);
    }
};

// The three prices are the opens at the first, second and replacement fills.
// They are made up. Each size is 10000 over its price, cut to 0.00001. The stop
// of the dearer entry, 500 below it, is met first: in the older-first book that is
// the first entry's, in the newer-first book the second's.
struct Book {
    double first;
    double second;
    double third;
    double first_qty;
    double second_qty;
    double third_qty;
};

// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are made up.
constexpr Book made_older_first{40200.0, 39800.0, 39650.0, 0.24875, 0.25125, 0.25220};
constexpr Book made_newer_first{42800.0, 42900.0, 42700.0, 0.23364, 0.23310, 0.23419};
#if __has_include("fixtures/pyramiding_bracket_admission/books.hpp")
#include "fixtures/pyramiding_bracket_admission/books.hpp"
#define PF_MORE_BOOKS 1
#else
#define PF_MORE_BOOKS 0
#endif
// Half the first entry is exactly one unit.
constexpr Book partial{100.0, 104.0, 103.0, 2.0, 1.0, 1.0};
constexpr double slice = 0.00000123456789;
constexpr double fine_step = 1e-14;
// Derived from rule 18 (docs/order-machine.md :632): a slice is 123456789 steps of 1e-14,
// 123.456789 units of 1e-8 whose nearest whole number is 123, so each close fills 0.00000123.
constexpr double slice_fill = 0.00000123;

enum class Exit { Ticks, Neither, NamedStop, PartialClose, Percent };

struct Lot {
    int entry_bar;
    double price;
    double units;
};

class SlotHost final : public Host {
public:
    SlotHost(Book book, Exit exit, bool is_long, bool any, double step, int slices)
        : Host(2, any, step, 100000.0), book_(book), exit_(exit), long_(is_long), slices_(slices) {}

    double price(double long_price) const {
        return long_ ? long_price : 2.0 * book_.first - long_price;
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        const bool shared = exit_ == Exit::Ticks || exit_ == Exit::Neither;
        if (bar == 0) {
            strategy_entry(shared ? "Long" : "A", long_, na, na, book_.first_qty);
        }
        if (bar == 1) {
            strategy_entry(shared ? "Long" : "B", long_, na, na, book_.second_qty);
        }
        if (bar == 2) {
            if (exit_ == Exit::NamedStop) {
                strategy_exit("Stop", "B", na, price(book_.second - distance));
            } else if (exit_ == Exit::PartialClose) {
                strategy_close("A", "", 1.0);
            } else if (exit_ == Exit::Percent) {
                strategy_exit("Half", "A", na, price(book_.first - 1.0), na, na, na, 50.0);
            }
        }
        if (bar >= 3 && bar < 3 + slices_) strategy_close("Long", "", slice);
        if (bar == 3 + slices_) {
            before = lots();
            strategy_entry(shared ? "Long" : "C", long_, na, na, book_.third_qty);
        }
        if (shared) tick_exit("Long");
        if (bar == 4 + slices_) after = lots();
    }

    std::vector<Lot> before;
    std::vector<Lot> after;

private:
    std::vector<Lot> lots() const {
        std::vector<Lot> result;
        for (const auto& lot : pyramid_entries_) {
            result.push_back({lot.entry_bar_index, lot.price, lot.qty});
        }
        return result;
    }

    Book book_;
    Exit exit_;
    bool long_;
    int slices_;
};

void check_lots(const std::vector<Lot>& got, const std::vector<Lot>& want,
                const std::string& when) {
    require(got.size() == want.size(), when + ": expected " + std::to_string(want.size())
            + " lots, saw " + std::to_string(got.size()));
    for (std::size_t i = 0; i < got.size(); ++i) {
        require(got[i].entry_bar == want[i].entry_bar && near(got[i].price, want[i].price)
                && near(got[i].units, want[i].units), when + ": wrong lot " + std::to_string(i));
    }
}

void check_slot(const Book& book, Exit exit, bool is_long, bool any, double step, int slices = 0) {
    SlotHost host(book, exit, is_long, any, step, slices);
    // A lower low reaches exactly one stop. For shorts, reflect all four prices.
    const auto bar = [&](int i, double open, double low) {
        const double a = host.price(low);
        const double b = host.price(open + tick);
        return Bar{host.price(open), std::max(a, b), std::min(a, b), host.price(open),
                   1000.0, start + i * hour};
    };
    const bool half = exit == Exit::PartialClose || exit == Exit::Percent;
    const bool older = book.first > book.second;
    const double stop = half ? book.first - 1.0 : std::max(book.first, book.second) - distance;
    const double low = exit == Exit::Neither ? book.second - tick : stop - tick;
    std::vector<Bar> bars{bar(0, book.first, book.first - tick),
                          bar(1, book.first, book.first - tick),
                          bar(2, book.second, book.second - tick), bar(3, book.second, low)};
    for (int i = 4; i <= 4 + slices; ++i) {
        bars.push_back(bar(i, book.third, book.third - tick));
    }
    host.replay(bars);

    const double closed = exit == Exit::Neither ? 0.0
        : half ? 1.0 : older ? book.first_qty : book.second_qty;
    // expectation corrected: 0.00022512 -> 0.00022395, because each cut spends 123456789 steps.
    const double first_left = std::round((book.first_qty - (any ? 0.0 : closed) - slices * slice) * 1e8) * 1e-8;
    const double second_left = book.second_qty - (any ? closed : 0.0);
    std::vector<Lot> want;
    if (first_left > 0.0) want.push_back({1, host.price(book.first), first_left});
    if (second_left > 0.0) want.push_back({2, host.price(book.second), second_left});
    check_lots(host.before, want, "before the third call");
    require(host.trade_count() == (closed > 0.0 ? 1 : 0) + slices, "wrong number of closing fills");
    if (closed > 0.0) {
        const auto trade = host.get_trade(0);
        const double fill = exit == Exit::PartialClose ? book.second : stop;
        const std::string exit_id = exit == Exit::PartialClose ? "Close entry(s) order A"
            : exit == Exit::Percent ? "Half" : exit == Exit::NamedStop ? "Stop" : "Long exit";
        require(trade.is_long == is_long && trade.entry_bar_index == (any ? 2 : 1)
                && trade.exit_bar_index == 3 && trade.exit_id == exit_id
                && near(trade.exit_price, host.price(fill))
                && near(trade.qty, closed), "wrong closing fill before the third entry");
    }
    for (int i = 0; i < slices; ++i) {
        const auto trade = host.get_trade(i + 1);
        require(trade.entry_bar_index == 1 && trade.exit_bar_index == 4 + i
                && near(trade.exit_price, host.price(book.third)) && near(trade.qty, slice_fill),
                "missing partial fill " + std::to_string(i));
    }
    if (!half && exit != Exit::Neither) {
        want.push_back({4 + slices, host.price(book.third), book.third_qty});
    }
    check_lots(host.after, want, "after the third call");
}

std::vector<Bar> hourly_bars() {
    constexpr std::int64_t first_hour = 400000 * hour;
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low, double close) {
        bars.push_back({open, high, low, close, 10.0,
                        first_hour + static_cast<std::int64_t>(bars.size()) * hour});
    };
    for (int i = 0; i < 21; ++i) add(2000, 2000, 2000, 2000);
    add(2000, 2200, 2000, 2200);  // 21: first signal
    add(2300, 2320, 2000, 2020);  // 22: first entry
    add(2020, 2500, 2020, 2500);  // 23: add signal
    add(2600, 2650, 2400, 2500);  // 24: second entry if admitted
    add(2400, 2450, 2050, 2200);  // 25: reaches 2100 only
    add(2150, 2250, 1750, 1950);  // 26: reaches 1800
    add(1950, 1950, 1950, 1950);
    return bars;
}

class ReportHost final : public Host {
public:
    explicit ReportHost(int cap) : Host(cap, false, 0.0001, 10000.0) {}

    void on_source_bar(const Bar& bar) override {
        const double fast = fast_.compute(bar.close);
        const double slow = slow_.compute(bar.close);
        if (trend_.compute(fast, slow)
            || (signed_position_size() > 0.0 && add_.compute(bar.close, fast))) {
            strategy_entry("Long", true);
        }
        tick_exit("Long");
    }

private:
    ta::EMA fast_{9};
    ta::EMA slow_{21};
    ta::Crossover trend_;
    ta::Crossover add_;
};

// Not measured on TradingView: the bars are invented and every expected value
// is derived by hand here.
// Both EMAs seed at 2000. At 21, the fast rises by 200/5 = 40 and the slow
// by 200/11, giving the first signal. The close at 22 (2020) is below fast
// (2036); at 23 the close (2500) crosses above fast (2128.8), giving the add.
// The two sizes are 1000/2200 (about 0.45) and
// 0.1 * (10000 + 200 * (1000/2200)) / 2500 (about 0.40). The second is
// smaller, so its stop takes only part of the first lot.
// The first bracket is 2300 +/- 500; the second is 2600 +/- 500. No target
// is touched. On 25, 2050 <= 2100 < 2400, and 2050 > 1800. With cap two,
// FIFO closes part of entry 22 at 2100. On 26, 1750 <= 1800 < 2150. The
// first bracket closes the rest of entry 22 and all of entry 24 at 1800.
// That is three rows, two at another entry's level. With cap one the add
// is refused, so only entry 22 closes, at its own level on 26.
void check_report(int cap) {
    struct Fill {
        int entry_bar;
        double entry;
        int exit_bar;
        double exit;
    };
    const auto fills = cap == 1 ? std::vector<Fill>{{22, 2300, 26, 1800}} : std::vector<Fill>{
        {22, 2300, 25, 2100}, {22, 2300, 26, 1800}, {24, 2600, 26, 1800},
    };
    auto bars = hourly_bars();
    const auto replay = [&](ReportHost& host, const char* label) {
        host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
        const auto& error = host.last_error();
        std::cerr << "cap " << cap << ' ' << label << " run error '" << error
                  << "', expected empty\n";
        require(error.empty(), "NOT COMPARED: run error '" + error + "', expected empty");
    };
    ReportHost host(cap);
    replay(host, "baseline");
    const int count = host.trade_count();
    const int expected = static_cast<int>(fills.size());
    std::cerr << "cap " << cap << " closed rows " << count << ", expected " << expected << '\n';
    require(count == expected, "NOT COMPARED: " + std::to_string(count) + " closed rows, expected "
            + std::to_string(expected));

    int other_level = 0;
    std::vector<Trade> trades;
    for (int i = 0; i < count; ++i) {
        const auto trade = host.get_trade(i);
        std::cerr << "  " << trade.entry_bar_index << '@' << trade.entry_price << " -> "
                  << trade.exit_bar_index << '@' << trade.exit_price << ": long " << trade.is_long
                  << ", IDs '" << trade.entry_id << "'/'" << trade.exit_id
                  << "', size " << trade.qty << ", open " << trade.open_at_end
                  << "; expected long 1, IDs 'Long'/'Long exit', positive size, open 0\n";
        require(trade.is_long && trade.entry_id == "Long" && trade.exit_id == "Long exit"
                && trade.qty > 0.0 && !trade.open_at_end, "unexpected trade side, id or size");
        if (!near(std::abs(trade.exit_price - trade.entry_price), distance)) ++other_level;
        trades.push_back(trade);
    }
    // A bracket can outlive its physical lot. Its owner must at least have
    // entered by the exit bar and supplied that price, even for a FIFO split.
    for (const auto& trade : trades) {
        const auto owns_level = [&](const Trade& owner) {
            return owner.entry_bar_index <= trade.exit_bar_index
                && near(std::abs(trade.exit_price - owner.entry_price), distance);
        };
        const bool has_owner = std::any_of(trades.begin(), trades.end(), owns_level);
        std::cerr << "  exit " << trade.exit_bar_index << '@' << trade.exit_price
                  << " has an earlier or equal entry " << distance << " away: " << has_owner
                  << ", expected 1\n";
        require(has_owner, "exit off every entry's bracket");
    }
    const int expected_other = cap == 1 ? 0 : 2;
    std::cerr << "  rows at another entry's level " << other_level
              << ", expected " << expected_other << '\n';
    require(other_level == expected_other, "wrong number of FIFO rows at another level");
    for (const auto& fill : fills) {
        const auto matches = [&](const Trade& trade) {
            return trade.entry_bar_index == fill.entry_bar && near(trade.entry_price, fill.entry)
                && trade.exit_bar_index == fill.exit_bar && near(trade.exit_price, fill.exit);
        };
        const auto matched = std::count_if(trades.begin(), trades.end(), matches);
        std::cerr << "  " << fill.entry_bar << '@' << fill.entry << " -> "
                  << fill.exit_bar << '@' << fill.exit << " matches " << matched
                  << ", expected 1\n";
        require(matched == 1, "missing or duplicate fill");
    }

    // Raising the low to 1850 skips the 1800 stop, removing one row at cap
    // one or two at cap two. The 2100 stop on 25 still closes one row at cap two.
    bars[26].low = 1850;
    ReportHost control(cap);
    replay(control, "control");
    const int changed = control.trade_count();
    const int expected_changed = cap == 1 ? 0 : 1;
    std::cerr << "  control closed rows " << changed << ", expected " << expected_changed
              << ", baseline " << count << '\n';
    require(changed == expected_changed && changed != count, "missing stop must change row count");
}

int failures = 0;

template<class Check>
void row(const std::string& name, Check check) {
    try {
        check();
        std::cout << "PASS " << name << '\n';
    } catch (const std::exception& e) {
        ++failures;
        std::cerr << "FAIL " << name << ": " << e.what() << '\n';
    }
}

void check_books(const Book& older_first, const Book& newer_first, const std::string& which) {
    for (double step : {fine_step, 0.00001}) {
        const std::string grid = (step == fine_step ? ", fine quantity step" : ", five-decimal step") + which;
        for (bool is_long : {true, false}) {
            const std::string side = is_long ? "long" : "short";
            row(side + ", older stop first" + grid, [&] {
                check_slot(older_first, Exit::Ticks, is_long, false, step);
            });
            row(side + ", newer stop first" + grid, [&] {
                check_slot(newer_first, Exit::Ticks, is_long, false, step);
            });
        }
        row("neither stop reached" + grid, [&] {
            check_slot(newer_first, Exit::Neither, true, false, step);
        });
        row("named stop with ANY" + grid, [&] {
            check_slot(newer_first, Exit::NamedStop, true, true, step);
        });
    }
    row("FIFO named stop with a declared step" + which, [&] {
        check_slot(newer_first, Exit::NamedStop, true, false, 0.00001);
    });
    // These closes all debit one record and cut the older of two surviving FIFO lots.
    row("newer stop then 256 unrounded partial closes" + which, [&] {
        check_slot(newer_first, Exit::Ticks, true, false, fine_step, 256);
    });
}
}

int main() {
    check_books(made_older_first, made_newer_first, "");
#if PF_MORE_BOOKS
    check_books(more_older_first, more_newer_first, ", more books");
#endif
    for (double step : {fine_step, 0.00001}) {
        const std::string grid = step == fine_step ? ", fine quantity step" : ", five-decimal step";
        row("partial strategy.close" + grid, [&] {
            check_slot(partial, Exit::PartialClose, true, false, step);
        });
        row("50% named exit" + grid, [&] {
            check_slot(partial, Exit::Percent, true, false, step);
        });
    }
    row("hourly bars, pyramiding 2", [] { check_report(2); });
    row("hourly bars, pyramiding 1", [] { check_report(1); });
    return failures == 0 ? 0 : 1;
}
