// A market entry at the close cannot use the high or low that preceded it.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.01;
constexpr double distance = 50000 * tick;
constexpr std::int64_t hour = 3600000;
constexpr std::int64_t first_hour = 430000 * hour;
constexpr int bar_count = 17;

struct Entry { int bar; double units; };
struct Slice { int entry; int bracket; double units; };

// The first window uses close prices 1000, 1100 and 900. The lower bracket
// levels are 500, 600 and 400 because 50000 * 0.01 = 500. Bar 4 reaches
// only 600, and bar 6 reaches 500 and 400. The edit window changes the
// active distance to 30000 * 0.01 = 300 at bar 5, so its 1000 entry closes
// at 700 on that bar.
// The second window uses close prices 1300, 900 and 1100. Its lower levels
// are 800, 400 and 600. Bars 11, 12 and 13 reach those levels in that order;
// with pyramiding three, the two-unit third entry is admitted and supplies
// two report rows.
// In the last window, bar 14 closes at 1000 after its low reaches 400.
// That preceding range is ignored, and bar 16 reaches the later upper level
// 1500.
std::vector<Bar> hourly_bars() {
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low, double close) {
        bars.push_back({open, high, low, close, 10.0,
                        first_hour
                            + static_cast<std::int64_t>(bars.size()) * hour});
    };
    add(1000, 1000, 1000, 1000);  // 0: separator.
    add(1000, 1050, 800, 1000);   // 1: first close entry.
    add(1000, 1200, 750, 1100);   // 2: middle close entry.
    add(1000, 1050, 700, 900);    // 3: third close entry.
    add(900, 930, 550, 650);      // 4: reaches the 600 level.
    add(800, 820, 650, 700);      // 5: the edited 700 level.
    add(700, 720, 350, 500);      // 6: reaches 500 and 400.
    add(1300, 1300, 1300, 1300);  // 7: separator.
    add(1300, 1350, 1200, 1300);  // 8: first FIFO entry.
    add(1200, 1250, 850, 900);    // 9: second FIFO entry.
    add(1000, 1150, 900, 1100);   // 10: two-unit FIFO entry.
    add(1000, 1050, 750, 800);    // 11: reaches 1300 - 500.
    add(700, 750, 550, 600);      // 12: reaches 1100 - 500.
    add(500, 550, 350, 400);      // 13: reaches 900 - 500.
    add(1000, 1100, 400, 1000);   // 14: close entry with an old low.
    add(1000, 1050, 950, 1000);   // 15: no bracket touch.
    add(1000, 1500, 950, 1400);   // 16: first eligible upper touch.
    return bars;
}

class Host final : public source::PineStrategyHost {
public:
    Host(int first, bool buy, bool at_close, int cap, const std::vector<Entry>& orders, int edit)
        : first_(first), buy_(buy), orders_(orders), edit_(edit) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.process_orders_on_close = at_close;
        config.pyramiding = cap;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
    }
    void on_source_bar(const Bar&) override {
        for (const auto& order : orders_)
            if (order.bar == first_ + pine_bar_index())
                strategy_entry("E", buy_, na, na, order.units);
        const double ticks = first_ + pine_bar_index() < edit_ ? 50000 : 30000;
        strategy_exit("X", "E", na, na, na, na, na, 100, "", na, "", ticks, ticks);
    }
private:
    int first_;
    bool buy_;
    const std::vector<Entry>& orders_;
    int edit_;
};

// The windows below have unambiguous first touches on both sides of the
// market. A gap through a resting level executes at the open.
std::pair<int, double> touch(const std::vector<Bar>& bars, int first, int last,
                             double basis, int edit) {
    for (int i = first; i <= last; ++i) {
        const auto& b = bars.at(i);
        const double d = i <= edit ? distance : 30000 * tick;
        if (std::abs(b.open - basis) >= d) return {i, b.open};
        const bool down = b.low <= basis - d;
        const bool up = b.high >= basis + d;
        if (down && up) throw std::runtime_error("ambiguous invented bar");
        if (down || up) return {i, basis + (up ? d : -d)};
        if (i == edit && std::abs(b.close - basis) >= 30000 * tick)
            return {i, b.close};
    }
    throw std::runtime_error("invented bars did not reach the bracket");
}

// Not measured on TradingView: the bars are invented and every expected value
// is derived by hand here.
bool check(const char* name, const std::vector<Bar>& bars, bool buy, bool at_close,
           int cap, std::vector<Entry> orders, int last, std::vector<Slice> slices,
           int edit = std::numeric_limits<int>::max()) {
    const int first = orders.front().bar;
    Host host(first, buy, at_close, cap, orders, edit);
    host.run(bars.data() + first, last - first + 1, "60", "60");

    const auto price = [&](int entry) {
        const int signal = orders.at(entry).bar;
        return at_close ? bars.at(signal).close : bars.at(signal + 1).open;
    };

    const bool ready = host.last_error().empty();
    std::cerr << (ready ? "  " : "  NOT COMPARED: ")
              << name << " replay error '" << host.last_error()
              << "', expected empty; bars " << (last - first + 1) << '\n';
    if (!ready) return false;

    const bool counts = host.trade_count() == static_cast<int>(slices.size())
        && host.report_trade_count() == host.trade_count();
    std::cerr << (counts ? "  " : "  NOT COMPARED: ")
              << name << " closed " << host.trade_count() << '/'
              << slices.size() << ", reports " << host.report_trade_count()
              << '/' << slices.size() << '\n';
    bool ok = counts;
    double close_fill = na;
    double expected_close_fill = na;
    double edited_level = na;
    for (int i = 0; i < static_cast<int>(slices.size()); ++i) {
        const auto& slice = slices[i];
        const int entry = orders.at(slice.entry).bar + (at_close ? 0 : 1);
        const auto [exit, level] = touch(
            bars, orders.at(slice.bracket).bar + 1, last,
            price(slice.bracket), edit);
        const bool fills_at_edited_close = at_close && exit == edit && level == bars[exit].close;
        if (fills_at_edited_close) {
            const double basis = price(slice.bracket);
            expected_close_fill = level;
            edited_level = basis + (level < basis ? -1.0 : 1.0) * 30000 * tick;
        }
        if (i >= host.trade_count()) continue;
        const auto trade = host.get_trade(i);
        if (fills_at_edited_close) close_fill = trade.exit_price;
        const bool match = trade.entry_bar_index == entry - first
            && trade.exit_bar_index == exit - first && trade.is_long == buy
            && trade.entry_time == bars[entry].timestamp
            && trade.exit_time == bars[exit].timestamp
            && trade.entry_id == "E" && trade.exit_id == "X"
            && trade.qty == slice.units
            && std::abs(trade.entry_price - price(slice.entry)) < 1e-7
            && std::abs(trade.exit_price - level) < 1e-7;
        std::cerr << (match ? "  " : "  NOT COMPARED: ")
                  << name << " trade " << i << " got "
                  << trade.entry_bar_index + first << '@' << trade.entry_price
                  << " -> " << trade.exit_bar_index + first << '@'
                  << trade.exit_price << " qty " << trade.qty
                  << "; expected " << entry << '@' << price(slice.entry)
                  << " -> " << exit << '@' << level << " qty " << slice.units
                  << '\n';
        ok &= match;
    }
    std::printf("%s %s %s closed=%d/%zu reports=%d/%zu",
                ok ? "PASS" : "FAIL", name, buy ? "long" : "short",
                host.trade_count(), slices.size(), host.report_trade_count(),
                slices.size());
    if (!std::isnan(expected_close_fill))
        std::printf(" close-fill=%.2f/%.2f edited-level=%.2f",
                    close_fill, expected_close_fill, edited_level);
    std::printf(" %s\n", host.last_error().c_str());
    return ok;
}

bool control(const std::vector<Bar>& bars) {
    const std::vector<Entry> orders{{14, 1}};
    Host baseline(14, true, true, 2, orders, std::numeric_limits<int>::max());
    baseline.run(bars.data() + 14, 3, "60", "60");

    auto changed_bars = bars;
    changed_bars.at(16).high = 1400;
    Host changed(14, true, true, 2, orders, std::numeric_limits<int>::max());
    changed.run(changed_bars.data() + 14, 3, "60", "60");

    const bool ready = baseline.last_error().empty() && changed.last_error().empty();
    std::cerr << (ready ? "  " : "  NOT COMPARED: ")
              << "control errors '" << baseline.last_error() << "'/'"
              << changed.last_error() << "', expected both empty\n";
    if (!ready) return false;

    const bool match = baseline.trade_count() == 1 && changed.trade_count() == 0;
    std::cerr << (match ? "  " : "  NOT COMPARED: ")
              << "control closed " << baseline.trade_count() << "/1 and "
              << changed.trade_count() << "/0\n";
    std::printf("%s control baseline=%d changed=%d\n",
                match ? "PASS" : "FAIL", baseline.trade_count(),
                changed.trade_count());
    return match;
}

// #1483 follow-up: a long's newly marketable limit fills at the editing bar's close,
// whether it equals the close or sits two ticks below; the unedited far limit stays open.
// measured on TradingView with owned scripts (2026-12-10); the bars are invented.
bool check_close_limit(int ticks_below, bool edit) {
    class LimitBook final : public source::PineStrategyHost {
    public:
        LimitBook(int offset, bool edit) : offset_(offset), edit_(edit) {
            attach_pine_execution_adapter();
            source::PineStrategyConfig config;
            config.process_orders_on_close = true;
            configure_pine_strategy(config);
            set_syminfo_mintick(0.25);
        }
        void on_source_bar(const Bar& bar) override {
            if (pine_bar_index() == 0) strategy_entry("L", true, na, na, 1);
            if (pine_bar_index() == 1) strategy_exit("X", "L", 96, na);
            if (pine_bar_index() == 3 && edit_) strategy_exit("X", "L", bar.close - offset_ * 0.25, na);
        }
    private:
        int offset_;
        bool edit_;
    } host(ticks_below, edit);
    const Bar bars[] = {{70, 71, 69, 70, 10, first_hour}, {71, 73, 70, 72, 10, first_hour + hour},
        {72, 74, 71, 73, 10, first_hour + 2 * hour}, {73, 77, 72, 76, 10, first_hour + 3 * hour},
        {74, 75, 72, 73, 10, first_hour + 4 * hour}};
    host.run(bars, 5, "60", "60");
    const int expected_closed = edit ? 1 : 0;
    if (!host.last_error().empty() || host.report_trade_count() != 1 || host.trade_count() != expected_closed) {
        std::cerr << "close limit NOT COMPARED: error '" << host.last_error() << "' expected ''; rows "
                  << host.report_trade_count() << " expected 1; closed " << host.trade_count()
                  << " expected " << expected_closed << '\n';
        return false;
    }
    const auto t = host.get_report_trade(0);
    const bool match = t.entry_id == "L" && t.is_long && t.qty == 1 && t.entry_bar_index == 0
        && t.entry_price == 70 && (edit ? !t.open_at_end && t.exit_id == "X"
                                          && t.exit_bar_index == 3 && t.exit_price == 76 : t.open_at_end);
    std::cerr << (match ? "PASS" : "FAIL") << " close limit edit=" << edit << " ticks=" << ticks_below
              << ": open " << t.open_at_end << " exit " << t.exit_bar_index << '@' << t.exit_price
              << (edit ? "; expected X on 3@76\n" : "; expected open\n");
    return match;
}
} // namespace

int main() {
    const auto bars = hourly_bars();
    if (bars.size() != bar_count) throw std::runtime_error("incomplete invented bars");
    bool ok = true;
    // On the edit bar only, separate the close from the 700 level by two ticks.
    // expectation corrected: 700 -> 699.98, because the edited exit fills at the close (result :267).
    auto edit_bars = bars;
    edit_bars[5].close -= 2 * tick;
    for (bool buy : {true, false}) {
        ok &= check("two closes", bars, buy, true, 2, {{1, 1}, {3, 1}}, 6,
                    {{0, 0, 1}, {1, 1, 1}});
        ok &= check("three closes", bars, buy, true, 3,
                    {{1, 1}, {2, 1}, {3, 1}}, 6,
                    {{0, 1, 1}, {1, 0, 1}, {2, 2, 1}});
        ok &= check("only newer edit marketable", edit_bars, buy, true, 2,
                    {{1, 1}, {2, 1}}, 6,
                    {{0, 1, 1}, {1, 0, 1}}, 5);
        ok &= check("bracket outlives FIFO lot", bars, buy, true, 3,
                    {{8, 1}, {9, 1}, {10, 2}}, 13,
                    {{0, 0, 1}, {1, 2, 1}, {2, 2, 1}, {2, 1, 1}});
        ok &= check("first eligible bar", bars, buy, true, 2,
                    {{14, 1}}, 16, {{0, 0, 1}});
    }
    ok &= check("default opens", bars, true, false, 2,
                {{1, 1}, {3, 1}}, 6,
                {{0, 0, 1}, {1, 1, 1}});
    ok &= control(bars);
    ok &= check_close_limit(2, true);
    ok &= check_close_limit(0, true);
    ok &= check_close_limit(0, false);
    return ok ? 0 : 1;
}
