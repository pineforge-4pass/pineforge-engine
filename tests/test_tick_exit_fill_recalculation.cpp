// The bracket belongs to an opening fill, even when FIFO closes another lot
// and the script immediately calls the exit again.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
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

std::vector<Bar> hourly_bars() {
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
    add(1050, 1080, 550, 1000);    // 6: edit keeps the old level through this close.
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
        const auto upper_leg = [&]() -> std::uint64_t {
            for (const auto& w : native_working_requests()) {
                const auto& req = w.definition->request;
                const bool right_trigger = buy_
                    ? std::holds_alternative<native_order::Limit>(req.trigger)
                    : std::holds_alternative<native_order::Stop>(req.trigger);
                if (req.label == "X" && right_trigger)
                    return w.definition->handle.incarnation;
            }
            return 0;
        };
        const bool edit_now = edit_ && i == 6;
        const auto before = edit_now ? upper_leg() : 0;
        const double lower_ticks = edit_ && i >= 6 ? 60000 : 50000;
        strategy_exit("X", "E", na, na, na, na, na, 100, "", na, "",
                      buy_ ? 50000 : lower_ticks, buy_ ? lower_ticks : 50000);
        if (edit_now) kept_upper = before != 0 && before == upper_leg();
    }
    std::array<int, 11> calls{};
    bool kept_upper = false;
private:
    bool buy_, calc_on_fills_, edit_, third_, refill_;
};

// Not measured on TradingView: the bars are invented and every expected value
// is derived by hand here.
// The first signal fills two units at bar 1 open 1000. The second signal fills
// one unit at bar 2 open 1100. A 50000-tick distance is 500: bar 5 low 550
// reaches the newer bracket at 1100 - 500 = 600, closing one FIFO unit from
// bar 1. Bar 7 low 350 reaches the older bracket at 1000 - 500 = 500.
// After the edit at bar 6, the previous definition remains active for bar 6;
// later the 60000-tick distance is 600, so the edited older level is 1000 - 600
// = 400. The optional third signal fills at bar 9 open 1300 and bar 10 low
// 650 reaches its edited 1300 - 600 = 700 level. Every open stays above its
// active lower level and every high stays below the upper level, so there is
// no gap or double touch. The refill adds one unit at bar 1, giving two
// opening slices at the same price with quantities 2 and 1.
int first_lower(const std::vector<Bar>& bars, int entry, int last, bool edit) {
    for (int i = entry; i <= last; ++i) {
        const double d = (edit && i > 6 ? 60000 : 50000) * 0.01;
        const auto& bar = bars.at(i);
        const double basis = bars.at(entry).open;
        if (bar.open <= basis - d || bar.high >= basis + 500.0)
            throw std::runtime_error("unexpected gap or upper-level touch");
        if (bar.low <= basis - d) return i;
    }
    throw std::runtime_error("missing lower-level touch");
}

bool check(const std::vector<Bar>& bars, bool buy, bool recalc, bool edit, bool third,
           bool refill = false) {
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
    const bool edit_state = !edit || host.kept_upper;
    std::cerr << (edit_state ? "  " : "  NOT COMPARED: ")
              << "edited upper handle kept " << host.kept_upper
              << ", expected " << (!edit || host.kept_upper) << '\n';
    ok &= edit_state;
    for (int i = 0; i < static_cast<int>(slices.size()); ++i) {
        const auto [entry, origin] = slices[i];
        const int touch = first_lower(bars, origin, last, edit);
        const double d = (edit && touch > 6 ? 60000 : 50000) * 0.01;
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
    const int fired = first_lower(bars, refill ? 1 : 2, last, edit);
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
    std::printf("%s %s %s %s entries=%d closed=%d/%zu calls-on-first-exit=%d %s\n",
                ok ? "PASS" : "FAIL", recalc ? "recalculate" : "default",
                buy ? "long" : "short", edit ? "edited" : refill ? "open-refill" : "standing",
                third ? 3 : 2,
                host.trade_count(), slices.size(), host.calls[fired], host.last_error().c_str());
    return ok;
}

bool edit_control(const std::vector<Bar>& bars) {
    Host baseline(true, true, true, true, false);
    baseline.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    auto changed = bars;
    changed[7].low = 450;
    Host control(true, true, true, true, false);
    control.run(changed.data(), static_cast<int>(changed.size()), "60", "60");
    const bool different = baseline.trade_count() == 3 && control.trade_count() == 2
        && baseline.trade_count() != control.trade_count();
    std::cerr << (different ? "  " : "  NOT COMPARED: ")
              << "edit control baseline closed " << baseline.trade_count()
              << ", changed closed " << control.trade_count()
              << "; expected 3 and 2\n";
    return different;
}
} // namespace

int main() {
    const auto bars = hourly_bars();
    if (bars.size() != bar_count) throw std::runtime_error("wrong hourly bar count");
    bool ok = true;
    for (bool buy : {true, false}) {
        ok &= check(bars, buy, true, false, false);
        ok &= check(bars, buy, true, true, true);
        ok &= check(bars, buy, true, false, false, true);
    }
    ok &= check(bars, true, false, false, false);
    ok &= edit_control(bars);
    return ok ? 0 : 1;
}
