#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

enum class Shape { Flat, Second, Held };
enum class Leg { Limit, Stop };
struct Case {
    Shape shape;
    bool is_long;
    Leg leg;
};

constexpr Case cases[] = {
    // measured on TradingView with owned scripts (2026-12-02)
    {Shape::Flat, false, Leg::Limit},
    // measured on TradingView with owned scripts (2026-12-02)
    {Shape::Flat, false, Leg::Stop},
    // measured on TradingView with owned scripts (2026-12-02)
    {Shape::Second, false, Leg::Limit},
    // measured on TradingView with owned scripts (2026-12-02)
    {Shape::Second, false, Leg::Stop},
    // measured on TradingView with owned scripts (2026-12-02)
    {Shape::Held, false, Leg::Limit},
    // measured on TradingView with owned scripts (2026-12-02)
    {Shape::Held, false, Leg::Stop},
    // measured on TradingView with owned scripts (2026-12-03)
    {Shape::Flat, true, Leg::Limit},
    // measured on TradingView with owned scripts (2026-12-03)
    {Shape::Flat, true, Leg::Stop},
    // measured on TradingView with owned scripts (2026-12-03)
    {Shape::Held, true, Leg::Limit},
    // measured on TradingView with owned scripts (2026-12-03)
    {Shape::Held, true, Leg::Stop},
    // Recorded on TradingView 2026-12-12: the buy fills first even when called second.
    // Long opens two; Short closes one and XL closes the other (limit measured 2026-12-03).
    {Shape::Second, true, Leg::Limit},
    // Recorded on TradingView 2026-12-12: the buy fills first even when called second.
    // Long opens two; Short closes one and XL closes the other (stop measured 2026-12-03).
    {Shape::Second, true, Leg::Stop},
};

constexpr int signal_bar = 2;
constexpr int fill_bar = signal_bar + 1;
const char* entry_id(bool is_long) { return is_long ? "Long" : "Short"; }
const char* exit_id(bool is_long) { return is_long ? "XL" : "XS"; }

std::array<Bar, 6> bars_for(const Case& c) {
    std::array<Bar, 6> bars{};
    for (int i = 0; i < static_cast<int>(bars.size()); ++i)
        bars[i] = {100, 101, 99, 100, 1000, 1'704'067'200'000LL + i * 900'000LL};
    // The two levels straddle the open; only one lies on the subsequent path.
    if (c.is_long == (c.leg == Leg::Limit)) bars[fill_bar].high = 103;
    else bars[fill_bar].low = 97;
    return bars;
}

struct EntryFill {
    std::string id;
    int bar;
    NativePathPhase phase;
    double opened;
    double closed;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(Case c) : c_(c) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.initial_capital = 10'000'000;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0 && c_.shape == Shape::Held)
            strategy_entry(entry_id(!c_.is_long), !c_.is_long);
        if (i == signal_bar) {
            if (c_.shape == Shape::Second)
                strategy_entry(entry_id(!c_.is_long), !c_.is_long);
            strategy_entry(entry_id(c_.is_long), c_.is_long);
            const double sign = c_.is_long ? 1 : -1;
            strategy_exit(exit_id(!c_.is_long), entry_id(!c_.is_long),
                          bar.close * (1 - sign * 0.5), bar.close * (1 + sign * 0.5));
            strategy_exit(exit_id(c_.is_long), entry_id(c_.is_long),
                          bar.close + sign * 2, bar.close - sign * 2);
        }
        if (i == fill_bar && live_position_size() != 0) strategy_close_all();
    }

    std::vector<EntryFill> entries;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        const auto& id = fill.request().label;
        if (id == "Long" || id == "Short")
            entries.push_back({id, fill.interval_index(), fill.cursor.point.path_phase,
                               fill.opened_units, fill.closed_units});
    }
    Case c_;
};

enum class Result { Pass, WrongExit, WrongSetup };
Result check(const Case& c) {
    const auto bars = bars_for(c);
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    const std::string name = std::string(c.is_long ? "long." : "short.")
        + (c.shape == Shape::Flat ? "flat." : c.shape == Shape::Second ? "second." : "held.")
        + (c.leg == Leg::Limit ? "limit" : "stop");
    const auto& fills = host.entries;
    const bool turns = c.shape != Shape::Flat;
    const auto opened = [](const EntryFill& fill, bool is_long, int bar) {
        return fill.id == entry_id(is_long) && fill.bar == bar
            && fill.phase == NativePathPhase::Open && (is_long ? fill.opened > 0 : fill.opened < 0);
    };
    const int prior_bar = c.shape == Shape::Held ? 1 : fill_bar;
    const bool buy_called_second = c.shape == Shape::Second && c.is_long;
    const bool setup = fills.size() == (turns ? 2U : 1U) && (buy_called_second
        ? opened(fills.front(), true, fill_bar) && fills.front().opened == 2 && fills.front().closed == 0
            && fills.back().id == entry_id(false) && fills.back().bar == fill_bar
            && fills.back().phase == NativePathPhase::Open
            && fills.back().closed == 1 && fills.back().opened == 0
        : (!turns || (opened(fills.front(), !c.is_long, prior_bar) && fills.front().closed == 0))
            && opened(fills.back(), c.is_long, fill_bar)
            && (turns ? fills.back().closed > 0 : fills.back().closed == 0));
    if (host.last_run_status() != 0 || !host.last_error().empty() || !setup) {
        std::cerr << name << " NOT COMPARED: expected ";
        if (buy_called_second) {
            std::cerr << "Long opens two and Short closes one";
        } else {
            if (turns) std::cerr << entry_id(!c.is_long) << " from flat at open " << prior_bar << ", then ";
            std::cerr << entry_id(c.is_long) << (turns ? " reversal" : " from flat");
        }
        std::cerr << " at open " << fill_bar << "; observed " << fills.size() << " entry fills:";
        for (const auto& f : fills)
            std::cerr << ' ' << f.id << '@' << f.bar << " open_phase=" << (f.phase == NativePathPhase::Open)
                      << " opened=" << f.opened << " closed=" << f.closed;
        std::cerr << " status=" << host.last_run_status() << " error=" << host.last_error() << '\n';
        return Result::WrongSetup;
    }

    int exits = 0;
    for (int i = 0; i < host.report_trade_count(); ++i) {
        const auto trade = host.get_report_trade(i);
        if (buy_called_second) {
            if (host.report_trade_count() != 2 || trade.entry_id != entry_id(true)
                || !trade.is_long || trade.qty != 1 || trade.open_at_end
                || trade.entry_bar_index != fill_bar || trade.exit_bar_index != fill_bar
                || trade.exit_id != (i == 0 ? entry_id(false) : exit_id(true))) {
                std::cerr << name << " FAIL: expected two long units closed by Short then XL at bar "
                          << fill_bar << "; observed " << host.report_trade_count() << " trades, "
                          << trade.entry_id << " -> " << trade.exit_id << " qty=" << trade.qty << '\n';
                return Result::WrongExit;
            }
            if (i == 0) continue;
        }
        if (trade.entry_id != entry_id(c.is_long)) continue;
        const bool profit = c.is_long ? trade.exit_price > trade.entry_price
                                      : trade.exit_price < trade.entry_price;
        const bool loss = c.is_long ? trade.exit_price < trade.entry_price
                                    : trade.exit_price > trade.entry_price;
        if (!trade.open_at_end && trade.exit_id == exit_id(c.is_long)
            && trade.entry_bar_index == fill_bar && trade.exit_bar_index == trade.entry_bar_index
            && (c.leg == Leg::Limit ? profit : loss)) {
            ++exits;
            continue;
        }
        std::cerr << name << " FAIL: expected " << exit_id(c.is_long) << " at bar " << fill_bar
                  << (c.leg == Leg::Limit ? " for profit" : " for loss") << "; observed "
                  << trade.entry_id << '@' << trade.entry_bar_index << " -> " << trade.exit_id
                  << '@' << trade.exit_bar_index << " open_at_end=" << trade.open_at_end
                  << " entry_price=" << trade.entry_price << " exit_price=" << trade.exit_price << '\n';
        return Result::WrongExit;
    }
    if (exits != 1) {
        std::cerr << name << " FAIL: expected one " << exit_id(c.is_long) << " at bar "
                  << fill_bar << " for the observed " << entry_id(c.is_long)
                  << " opening; observed " << exits << '\n';
        return Result::WrongExit;
    }
    std::cout << name << " PASS\n";
    return Result::Pass;
}
} // namespace

int main() {
    int status = 0;
    for (const auto& c : cases) {
        const auto result = check(c);
        if (result == Result::WrongSetup) return 2;
        if (result == Result::WrongExit) status = 1;
    }
    return status;
}
