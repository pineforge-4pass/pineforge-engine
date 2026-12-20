// The bracket belongs to an opening fill, even when FIFO closes another lot
// and the script immediately calls the exit again.
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t hour = 3600000;
constexpr std::int64_t first_hour = 410000 * hour;
constexpr int bar_count = 11;
constexpr int edit_index = 6;

std::vector<Bar> hourly_bars(bool touch_old_level = false) {
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low, double close) {
        bars.push_back({open, high, low, close, 10.0,
                        first_hour + static_cast<std::int64_t>(bars.size()) * hour});
    };
    add(1000, 1000, 1000, 1000);  // 0: signal the first two-unit opening.
    add(1000, 1020, 980, 1010);    // 1: first opening; refill may use this open.
    add(1100, 1120, 1080, 1100);   // 2: second one-unit opening.
    add(1050, 1080, 850, 1000);
    add(1050, 1080, 750, 1000);
    add(1050, 1080, 550, 1000);    // 5: 1100 - 500 reaches 600.
    // 6: only the replay with low and close 450 reaches 500 before the edit.
    add(1050, 1080, touch_old_level ? 450 : 550, touch_old_level ? 450 : 1000);
    add(550, 580, 350, 500);       // 7: reaches 500 or edited 400.
    add(800, 820, 780, 800);       // 8: signal the optional third opening.
    add(1300, 1320, 1280, 1300);   // 9: third opening.
    add(800, 820, 650, 780);       // 10: 1300 - 600 reaches 700.
    return bars;
}

class Host final : public source::PineStrategyHost {
public:
    Host(bool buy, bool recalc, bool edit, bool third, bool refill)
        : buy_(buy), calc_on_fills_(recalc), edit_(edit), third_(third), refill_(refill) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.calc_on_order_fills = recalc;
        config.pyramiding = third ? 3 : 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        ++calls.at(i);
        // One entry instruction per signal. Every fill callback still calls
        // the exit, including the callback immediately after the first close.
        if (calls[i] == 1) {
            if (i == 0) strategy_entry("E", buy_, na, na, 2);
            if (third_ && i == 8) strategy_entry("E", buy_, na, na, 1);
        }
        // A refill placed in the opening callback can fill at that same
        // open. The other rows place the add at the ordinary close.
        if (i == 1 && calls[i] == (calc_on_fills_ && !refill_ ? 2 : 1))
            strategy_entry("E", buy_, na, na, 1);
        const auto upper_leg = [&]() {
            const auto& view = pending_intent_view();
            for (int j = 0; j < view.size(); ++j) {
                pf_pending_order_v1_t row{};
                if (view.copy_v1(j, &row) != 0) return na;
                const double upper = buy_ ? row.limit_price : row.stop_price;
                if (std::strcmp(row.id, "X") == 0 && std::strcmp(row.from_entry, "E") == 0
                    && row.is_long == !buy_ && row.qty == 2 && std::isfinite(upper))
                    return upper;
            }
            return na;
        };
        const bool edit_now = edit_ && i == edit_index;
        if (edit_now) upper_before = upper_leg();
        const double lower_ticks = edit_ && i >= edit_index ? 60000 : 50000;
        strategy_exit("X", "E", na, na, na, na, na, 100, "", na, "",
                      buy_ ? 50000 : lower_ticks, buy_ ? lower_ticks : 50000);
        if (edit_now) upper_after = upper_leg();
    }
    std::array<int, bar_count> calls{};
    double upper_before = na, upper_after = na;
private:
    bool buy_, calc_on_fills_, edit_, third_, refill_;
};

// Not measured on TradingView: the bars are invented and every expected value
// is derived by hand here.
// The first signal fills two units at bar 1 open 1000. The second signal fills
// one unit at bar 2 open 1100. A 50000-tick distance is 500: bar 5 low 550
// reaches the newer bracket at 1100 - 500 = 600, closing one FIFO unit from
// bar 1. Without an edit, bar 7 low 350 reaches the older bracket at 500.
// With a low and close of 450, bar 6 crosses 500 before the first edit
// and misses 400. One fill closes a unit from each lot. The script runs
// once for the fill and once at the close, already flat both times.
// With low 550 the only call on bar 6 is at the close. The older bracket
// survives and fills at 1000 - 600 = 400 on bar 7.
// The optional third signal fills at bar 9 open 1300 and bar 10 low
// 650 reaches its edited 1300 - 600 = 700 level. Every open stays above its
// active lower level and every high stays below the upper level, so there is
// no gap or double touch. The refill adds one unit at bar 1, giving two
// opening slices at the same price with quantities 2 and 1.
double lower_distance(int bar, bool edit) {
    return (edit && bar > edit_index ? 60000 : 50000) * 0.01;
}

int first_lower(const std::vector<Bar>& bars, int entry, int last, bool edit) {
    for (int i = entry; i <= last; ++i) {
        const double d = lower_distance(i, edit);
        const auto& bar = bars.at(i);
        const double basis = bars.at(entry).open;
        if (bar.open <= basis - d || bar.high >= basis + 500.0)
            throw std::runtime_error("unexpected gap or upper-level touch");
        if (bar.low <= basis - d) return i;
    }
    throw std::runtime_error("missing lower-level touch");
}

bool check(const std::vector<Bar>& bars, bool buy, bool recalc, bool edit, bool third,
           bool refill = false, bool touches_on_edit = false) {
    const int last = static_cast<int>(bars.size()) - 1;
    Host host(buy, recalc, edit, third, refill);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    // The second bracket spends one unit of the older two-unit FIFO lot.
    // The first bracket is still for two units: it drains that lot and the
    // newer lot. The newer bracket must not be resurrected in its callback.
    struct Slice { int fifo, bracket; };
    std::vector<Slice> slices = refill ? std::vector<Slice>{{1, 1}, {1, 1}}
                                       : std::vector<Slice>{{1, 2}, {1, 1}, {2, 1}};
    if (third) slices.push_back({9, 9});
    const bool ready = host.last_error().empty();
    std::cerr << (ready ? "  " : "  NOT COMPARED: ")
              << "replay error '" << host.last_error() << "', bars " << bars.size()
              << ", expected " << bar_count << '\n';
    if (!ready) return false;
    const bool counts = static_cast<int>(slices.size()) == host.trade_count()
        && host.report_trade_count() == host.trade_count();
    std::cerr << (counts ? "  " : "  NOT COMPARED: ")
              << "closed " << host.trade_count() << ", reported "
              << host.report_trade_count() << "; expected " << slices.size() << '\n';
    bool ok = counts;
    if (!counts) return false;
    const int older_touch = edit ? first_lower(bars, 1, last, edit) : -1;
    const int fired = first_lower(bars, refill ? 1 : 2, last, edit);
    // derived from the rule; the old value had no TradingView reading
    if (touches_on_edit && (fired != 5 || older_touch != edit_index)) {
        std::cerr << "  NOT COMPARED: newer and older touches on " << fired << '/'
                  << older_touch << ", expected 5/" << edit_index << '\n';
        return false;
    }
    // The remaining two-unit bracket uses the first opening's price.
    const double upper = bars[1].open + 500.0;
    if (edit && !touches_on_edit) {
        const bool kept = host.upper_before == upper && host.upper_after == upper;
        std::cerr << (kept ? "  " : "  NOT COMPARED: ")
                  << "upper price before and after " << host.upper_before << '/'
                  << host.upper_after << ", expected " << upper << '/' << upper << '\n';
        ok &= kept;
    }
    for (int i = 0; i < static_cast<int>(slices.size()); ++i) {
        const auto [entry, origin] = slices[i];
        const int touch = first_lower(bars, origin, last, edit);
        const double d = lower_distance(touch, edit);
        if (i >= host.trade_count()) {
            std::cerr << "  NOT COMPARED: missing trade " << i << '\n';
            ok = false;
            continue;
        }
        const auto t = host.get_trade(i);
        const double qty = refill && i == 0 ? 2 : 1;
        const bool match = t.entry_id == "E" && t.exit_id == "X" && t.is_long == buy
            && t.qty == qty && t.entry_bar_index == entry && t.exit_bar_index == touch
            && t.entry_time == bars[entry].timestamp
            && t.exit_time == bars[touch].timestamp
            && std::abs(t.entry_price - bars[entry].open) < 1e-7
            && std::abs(t.exit_price - (bars[origin].open - d)) < 1e-7;
        std::cerr << (match ? "  " : "  NOT COMPARED: ")
                  << "trade " << i << " got " << t.entry_bar_index << '@'
                  << t.entry_price << " -> " << t.exit_bar_index << '@'
                  << t.exit_price << " size " << t.qty << "; expected "
                  << entry << '@' << bars[entry].open << " -> " << touch << '@'
                  << bars[origin].open - d << " size " << qty << '\n';
        ok &= match;
    }
    if (refill) {
        const bool callbacks = host.calls[1] >= 3 && host.calls[fired] > 1;
        std::cerr << (callbacks ? "  " : "  NOT COMPARED: ")
                  << "refill callbacks bar 1=" << host.calls[1]
                  << ", touch bar " << fired << '=' << host.calls[fired]
                  << "; expected at least 3 and greater than 1\n";
        ok &= callbacks;
        if (host.trade_count() == 2) {
            const bool distinct = host.get_trade(0).entry_incarnation
                != host.get_trade(1).entry_incarnation;
            std::cerr << (distinct ? "  " : "  NOT COMPARED: ")
                      << "refill incarnations distinct " << distinct << ", expected 1\n";
            ok &= distinct;
        }
    } else if (recalc) {
        const bool callbacks = host.calls[1] > 1 && host.calls[2] > 1
            && host.calls[fired] > 1;
        std::cerr << (callbacks ? "  " : "  NOT COMPARED: ")
                  << "recalculation callbacks bar 1=" << host.calls[1]
                  << ", bar 2=" << host.calls[2] << ", touch bar " << fired
                  << '=' << host.calls[fired] << "; expected all greater than 1\n";
        ok &= callbacks;
    } else {
        const bool callbacks = std::all_of(host.calls.begin(), host.calls.end(),
                                           [](int n) { return n == 1; });
        std::cerr << (callbacks ? "  " : "  NOT COMPARED: ")
                  << "default callback count is one on every bar, expected 1: "
                  << callbacks << '\n';
        ok &= callbacks;
    }
    const int want_edit_calls = touches_on_edit ? 2 : 1;
    // derived from the rule; the old value had no TradingView reading
    if (edit) ok &= host.calls[edit_index] == want_edit_calls;
    std::printf("%s %s %s %s bars=%zu/%d entries=%d closed=%d/%zu "
                "reports=%d/%zu calls-on-first-exit=%d",
                ok ? "PASS" : "FAIL", recalc ? "recalculate" : "default",
                buy ? "long" : "short", touches_on_edit ? "old-level-on-edit"
                    : edit ? "edited" : refill ? "open-refill" : "standing",
                bars.size(), bar_count, third ? 3 : 2, host.trade_count(), slices.size(),
                host.report_trade_count(), slices.size(), host.calls[fired]);
    if (edit) {
        std::printf(" edit-bar=%d calls-on-edit-bar=%d/%d",
                    edit_index, host.calls[edit_index], want_edit_calls);
        if (!touches_on_edit) std::printf(" upper-price=%.2f/%.2f", host.upper_after, upper);
        for (std::size_t i = 0; i < slices.size(); ++i) {
            const int origin = slices[i].bracket;
            if (origin != 1 && origin != 2) continue;
            const int touch = origin == 1 ? older_touch : fired;
            const double level = bars[origin].open - lower_distance(touch, edit);
            const auto t = host.get_trade(static_cast<int>(i));
            std::printf(" exit-%zu=%d@%.2f/%d@%.2f time=%lld/%lld", i,
                        t.exit_bar_index, t.exit_price, touch, level,
                        static_cast<long long>(t.exit_time),
                        static_cast<long long>(bars[touch].timestamp));
        }
    }
    std::printf(" %s\n", host.last_error().c_str());
    return ok;
}

bool edit_control(const std::vector<Bar>& bars) {
    Host baseline(true, true, true, true, false);
    baseline.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    auto changed = bars;
    changed[7].low = 450;
    Host control(true, true, true, true, false);
    control.run(changed.data(), static_cast<int>(changed.size()), "60", "60");
    const bool clean = baseline.last_error().empty() && control.last_error().empty();
    const bool match = clean && baseline.trade_count() == 4 && control.trade_count() == 2;
    std::cerr << (match ? "  " : "  NOT COMPARED: ")
              << "edit control baseline closed " << baseline.trade_count()
              << ", changed closed " << control.trade_count()
              << "; expected 4 and 2, errors '" << baseline.last_error() << "' and '"
              << control.last_error() << "', expected both empty\n";
    return match;
}

// #1483 follow-up: an exit edited after an add fills at the open uses the new loss
// distance for the rest of that bar, even if the price crosses the old stop first.
// measured on TradingView with owned scripts (2026-12-10); the bars are invented.
bool edit_after_open_fill(const char* name, Bar edit_bar, int expected_exit) {
    class EditBook final : public source::PineStrategyHost {
    public:
        EditBook() {
            attach_pine_execution_adapter();
            source::PineStrategyConfig config;
            config.calc_on_order_fills = true;
            config.pyramiding = 2;
            configure_pine_strategy(config);
            set_syminfo_mintick(1);
        }
        void on_source_bar(const Bar&) override {
            const int i = pine_bar_index();
            if (i == 0) strategy_entry("A1", true, na, na, 1);
            if (i == 1 && !armed && signed_position_size() == 1) {
                armed = true;
                strategy_exit("X1", "A1", na, na, na, na, na, 100, "", na, "", na, 6);
            }
            if (i == 2) strategy_entry("A2", true, na, na, 1);
            if (i == 3 && !edited && signed_position_size() == 2) {
                edited = true;
                const auto point = current_execution_point();
                if (point && point->decision.coordinate.path_phase == NativePathPhase::Open)
                    edit_price = point->price;
                strategy_exit("X1", "A1", na, na, na, na, na, 100, "", na, "", na, 11);
            }
        }
        bool armed = false, edited = false;
        double edit_price = na;
    } host;
    const Bar bars[] = {
        {80, 80, 80, 80, 10, first_hour}, {80, 81, 79, 80, 10, first_hour + hour},
        {81, 82, 80, 81, 10, first_hour + 2 * hour}, edit_bar,
        {78, 80, 68, 78, 10, first_hour + 4 * hour}
    };
    host.run(bars, 5, "60", "60");
    if (!host.last_error().empty() || !host.armed || !host.edited || host.edit_price != edit_bar.open
        || host.trade_count() != 1 || host.report_trade_count() != 2) {
        std::cerr << name << " NOT COMPARED: error '" << host.last_error() << "' expected ''; armed/edited "
                  << host.armed << '/' << host.edited << " expected 1/1; edit at " << host.edit_price
                  << " expected " << edit_bar.open << "; closed/reported " << host.trade_count() << '/'
                  << host.report_trade_count() << " expected 1/2\n";
        return false;
    }
    const Trade first = host.get_trade(0);
    const Trade add = host.get_report_trade(1);
    const bool match = first.entry_id == "A1" && first.entry_bar_index == 1 && first.entry_price == 80
        && first.exit_id == "X1" && first.qty == 1 && first.exit_bar_index == expected_exit
        && first.exit_price == 69 && add.open_at_end && add.entry_id == "A2"
        && add.entry_bar_index == 3 && add.entry_price == edit_bar.open && add.qty == 1;
    std::cerr << (match ? "PASS " : "FAIL ") << name << ": " << first.entry_id << '/' << first.exit_id
              << " on " << first.exit_bar_index << '@' << first.exit_price << "; expected A1/X1 on "
              << expected_exit << "@69; remaining " << add.entry_id << ", expected A2\n";
    return match;
}
} // namespace

int main() {
    const auto bars = hourly_bars();
    const auto through_close = hourly_bars(true);
    if (bars.size() != bar_count || through_close.size() != bar_count) {
        std::cerr << "  NOT COMPARED: bars " << bars.size() << '/' << through_close.size()
                  << ", expected " << bar_count << " of each\n";
        return 1;
    }
    bool ok = true;
    for (bool buy : {true, false}) {
        ok &= check(bars, buy, true, false, false);
        ok &= check(bars, buy, true, true, true);
        // derived from the rule; the old value had no TradingView reading
        ok &= check(through_close, buy, true, true, true, false, true);
        ok &= check(bars, buy, true, false, false, true);
    }
    ok &= check(bars, true, false, false, false);
    ok &= edit_control(bars);
    constexpr auto edit_time = first_hour + 3 * hour;
    ok &= edit_after_open_fill("only old stop reached", {83, 84, 72, 79, 10, edit_time}, 4);
    ok &= edit_after_open_fill("both stops reached high first", {83, 84, 68, 79, 10, edit_time}, 3);
    ok &= edit_after_open_fill("both stops reached low first", {78, 92, 68, 81, 10, edit_time}, 3);
    return ok ? 0 : 1;
}
