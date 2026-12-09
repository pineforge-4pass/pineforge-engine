// Each entry supplies its own price. Repeating the exit preserves a group
// deduction; a filled bracket stays spent.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <iostream>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>
namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr double distance = 0.01 * 50000;
constexpr int bar_count = 11;
constexpr int first_touch = 9;
constexpr int later_entry = 6;
constexpr int ordinary_entry = 7;

std::vector<Bar> hourly_bars() {
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low, double close) {
        bars.push_back({open, high, low, close, 10.0,
                        420000 * 3600000LL
                            + static_cast<std::int64_t>(bars.size()) * 3600000});
    };
    add(1000, 1000, 1000, 1000);  // 0: signal the first entry.
    add(1000, 1020, 980, 1000);    // 1: first opening.
    add(950, 980, 850, 950);
    add(950, 970, 850, 950);
    add(950, 970, 850, 950);
    add(850, 870, 750, 850);       // 5: signal the lower later entry.
    add(800, 820, 750, 800);       // 6: lower later entry fills.
    add(900, 920, 850, 900);       // 7: ordinary newer entry fills.
    add(700, 720, 650, 700);       // 8: independent market close fills.
    add(600, 620, 350, 550);       // 9: reaches 500 and 400, not 300.
    add(550, 570, 250, 300);       // 10: reaches the 300 level.
    return bars;
}

class Host final : public source::PineStrategyHost {
public:
    Host(bool buy, bool group, int entries, bool reissue, bool larger, int newer, bool trim = false)
        : buy_(buy), group_(group), entries_(entries), reissue_(reissue), larger_(larger),
          newer_(newer), trim_(trim) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.pyramiding = entries;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0 || i == newer_ - 1 || (entries_ == 3 && i == 5))
            strategy_entry("E", buy_, na, na,
                           ((trim_ && i == 0) || (larger_ && i == newer_ - 1)) ? 2 : 1);
        if (i < (trim_ ? 7 : 9) || reissue_)
            strategy_exit("X", "E", na, na, na, na, na, 100, "", na,
                          group_ ? "shared" : "", 50000, 50000);
        if (trim_ && i == 7) strategy_close("E", "", 1);
        if (i == first_touch) units_after_touch = std::abs(signed_position_size());
    }
    double units_after_touch = na;
private:
    bool buy_, group_;
    int entries_;
    bool reissue_, larger_;
    int newer_;
    bool trim_;
};

// Not measured on TradingView: the bars are invented and every expected value
// is derived by hand here.
bool check(const std::vector<Bar>& bars, bool buy, bool group, int entries, bool reissue,
           bool larger = false, bool later_touch = false) {
    const int newer = later_touch ? later_entry : ordinary_entry;
    std::vector<int> origins{1};
    if (entries == 3) origins.push_back(later_entry);
    origins.push_back(newer);
    // Bar 9 reaches the higher entry's lower levels first and closes at 550.
    // Bar 10 opens above every lower level and reaches the later entry's level.
    for (const int entry : origins) {
        const double lower = bars.at(entry).open - distance;
        const int first = entry == later_entry ? 10 : first_touch;
        for (int i = entry; i != static_cast<int>(bars.size()); ++i) {
            if (bars[i].high >= lower + 2 * distance || bars[i].open <= lower
                || (bars[i].low <= lower) != (i >= first))
                throw std::runtime_error("unexpected hourly bracket crossings");
        }
    }
    if (!(bars[1].open > bars[ordinary_entry].open
          && bars[ordinary_entry].open > bars[later_entry].open))
        throw std::runtime_error("expected distinct synthetic entry levels");
    Host host(buy, group, entries, reissue, larger, newer);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    const int closed = group ? 1 + (larger ? 1 : 0) : entries;
    const int reported = entries + (larger ? 1 : 0);
    const double expected_after = later_touch ? 2 : (group ? entries - 1 : entries - 2);
    const bool ready = host.last_error().empty();
    std::cerr << (ready ? "  " : "  NOT COMPARED: ")
              << "replay error '" << host.last_error() << "', bars " << bars.size()
              << ", expected " << bar_count << '\n';
    if (!ready) return false;
    const bool counts = host.trade_count() == closed
        && host.report_trade_count() == reported
        && host.units_after_touch == expected_after;
    std::cerr << (counts ? "  " : "  NOT COMPARED: ")
              << "closed " << host.trade_count() << '/' << closed
              << ", reported " << host.report_trade_count() << '/' << reported
              << ", units after touch " << host.units_after_touch << '/'
              << expected_after << '\n';
    bool ok = counts;
    for (int i = 0; i < reported && i < host.report_trade_count(); ++i) {
        const auto t = host.get_report_trade(i);
        const int entry = origins.at(larger && i == 2 ? 1 : i);
        const int owner = i == 0 ? 1 : (i == 1 ? newer : later_entry);
        const bool next_bar = (group && i > (larger ? 1 : 0)) || owner == later_entry;
        const int exit = next_bar ? 10 : first_touch;
        const double level = bars[owner].open - distance;
        const bool open = i >= closed;
        const bool match = t.entry_bar_index == entry
            && t.entry_time == bars[entry].timestamp && t.is_long == buy
            && t.qty == 1 && t.entry_id == "E"
            && std::abs(t.entry_price - bars[entry].open) < 1e-7
            && t.open_at_end == open
            && (open || (t.exit_id == "X" && t.exit_bar_index == exit
                         && t.exit_time == bars[exit].timestamp
                         && std::abs(t.exit_price - level) < 1e-7));
        std::cerr << (match ? "  " : "  NOT COMPARED: ")
                  << "report " << i << " got " << t.entry_bar_index << '@'
                  << t.entry_price << " -> " << t.exit_bar_index << '@'
                  << t.exit_price << " open " << t.open_at_end << "; expected "
                  << entry << '@' << bars[entry].open << " -> "
                  << (open ? -1 : exit) << '@' << (open ? 0.0 : level)
                  << " open " << open << '\n';
        ok &= match;
    }
    std::printf("%s %s %s entries=%d %s %s closed=%d/%d after-touch=%.2f %s\n",
                ok ? "PASS" : "FAIL", group ? "shared" : "default", buy ? "long" : "short",
                entries, later_touch ? "later-touch" : larger ? "unequal" : "equal",
                reissue ? "reissue" : "no-reissue",
                host.trade_count(), closed, host.units_after_touch, host.last_error().c_str());
    return ok;
}

// Not measured on TradingView: the bars are invented and every expected value
// is derived by hand here.
// The 50000-tick bracket is 500 points because 50000 * 0.01 = 500. The
// entries at 1000, 900 and 800 therefore have lower levels 500, 400 and 300.
// Bar 9 falls from 600 to 350, crossing 500 and then 400; bar 10 falls from
// 550 to 250 and crosses 300. The grouped two-entry case closes one unit at
// bar 9 and leaves one. With the first entry sized two, the report splits the
// newer two-unit entry into two one-unit rows. The independent-close case
// closes one first-entry unit at bar 8 open 700, then its 500 level at bar 9,
// leaving the newer 900 entry open.
bool independent_close(const std::vector<Bar>& bars, bool buy) {
    Host host(buy, true, 2, false, false, ordinary_entry, true);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    const bool ready = host.last_error().empty();
    const bool counts = host.trade_count() == 2 && host.report_trade_count() == 3;
    std::cerr << ((ready && counts) ? "  " : "  NOT COMPARED: ")
              << "independent close error '" << host.last_error() << "', closed "
              << host.trade_count() << "/2, reported " << host.report_trade_count()
              << "/3\n";
    if (!ready || !counts) return false;
    const auto close = host.get_trade(0);
    const auto stop = host.get_trade(1);
    const auto open = host.get_report_trade(2);
    const bool ok = close.entry_bar_index == 1 && stop.entry_bar_index == 1
        && close.entry_time == bars[1].timestamp && stop.entry_time == bars[1].timestamp
        && std::abs(close.entry_price - bars[1].open) < 1e-7
        && std::abs(stop.entry_price - bars[1].open) < 1e-7
        && close.exit_bar_index == 8 && close.exit_time == bars[8].timestamp
        && std::abs(close.exit_price - bars[8].open) < 1e-7
        && close.exit_id == "__close__E" && stop.exit_id == "X"
        && stop.exit_bar_index == 9 && stop.exit_time == bars[9].timestamp
        && std::abs(stop.exit_price - (bars[1].open - distance)) < 1e-7
        && close.qty == 1 && stop.qty == 1 && open.qty == 1 && open.open_at_end
        && open.entry_bar_index == ordinary_entry
        && open.entry_time == bars[ordinary_entry].timestamp
        && std::abs(open.entry_price - bars[ordinary_entry].open) < 1e-7
        && close.is_long == buy && stop.is_long == buy && open.is_long == buy;
    std::cerr << (ok ? "  " : "  NOT COMPARED: ")
              << "independent close at 8@700, stop at 9@500, remaining entry "
              << ordinary_entry << "@900; expected " << ok << '\n';
    std::printf("%s shared %s independent-close closed=%d/2 %s\n",
                ok ? "PASS" : "FAIL", buy ? "long" : "short",
                host.trade_count(), host.last_error().c_str());
    return ok;
}

bool control(const std::vector<Bar>& bars) {
    Host baseline(true, true, 2, false, false, ordinary_entry);
    baseline.run(bars.data(), static_cast<int>(bars.size()), "60", "60");

    auto changed_bars = bars;
    changed_bars.at(first_touch).low = 550;
    Host changed(true, true, 2, false, false, ordinary_entry);
    changed.run(changed_bars.data(), static_cast<int>(changed_bars.size()), "60", "60");

    const bool ready = baseline.last_error().empty() && changed.last_error().empty();
    std::cerr << (ready ? "  " : "  NOT COMPARED: ")
              << "control errors '" << baseline.last_error() << "'/'"
              << changed.last_error() << "', expected both empty\n";
    if (!ready) return false;

    const bool differs = baseline.units_after_touch != changed.units_after_touch;
    std::cerr << (differs ? "  " : "  NOT COMPARED: ")
              << "baseline units after bar " << first_touch << ' '
              << baseline.units_after_touch << "/1, changed "
              << changed.units_after_touch << "/2, result differs " << differs << "/1\n";
    std::printf("%s control baseline-after=%.2f changed-after=%.2f\n",
                differs ? "PASS" : "FAIL", baseline.units_after_touch,
                changed.units_after_touch);
    return baseline.units_after_touch == 1 && changed.units_after_touch == 2 && differs;
}
} // namespace

int main() {
    const auto bars = hourly_bars();
    if (bars.size() != bar_count) throw std::runtime_error("incomplete invented bars");
    bool ok = true;
    for (bool buy : {true, false}) {
        ok &= check(bars, buy, true, 2, false);
        ok &= check(bars, buy, true, 2, true);
        ok &= check(bars, buy, true, 3, true);
        ok &= check(bars, buy, true, 2, false, true);
        ok &= check(bars, buy, true, 2, true, true);
        ok &= check(bars, buy, true, 2, false, true, true);
        ok &= check(bars, buy, true, 2, true, true, true);
        ok &= independent_close(bars, buy);
    }
    ok &= check(bars, true, false, 3, true);
    ok &= control(bars);
    return ok ? 0 : 1;
}
