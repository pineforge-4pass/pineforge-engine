// SPDX-License-Identifier: Apache-2.0
// On quiet bars the driver calls a program bar by bar and writes down once, for all of them,
// what they leave behind. A compiled script is such a program too. Each script here runs twice:
// as it is, and once more with a call at every input, which keeps each of its bars on the
// ordinary way. Both must read the same at every bar, get the same answers and leave the same
// trades, curve, digests and report file behind.
//
// Red where the quiet bars of a script don't go by together, or where a script reads there what
// they have not yet written down.
#include "../src/native_execution_consumer.hpp"
#include "acceptance_sink_fixture.hpp"
#include "report_sink_failure_fixture.hpp"

#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    // Does the bar go by together with others? This is no question to the run.
    static bool in_stretch(const NativeExecutionConsumer& run) {
        return run.watch_ == NativeExecutionConsumer::Watch::Owed;
    }
};
}  // inline namespace engine_script_run_v23
}  // namespace pineforge

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000, day = 1440 * minute;
constexpr std::int64_t monday = 1704067200000LL; // midnight in UTC
constexpr double none = std::numeric_limits<double>::quiet_NaN();

int failures = 0;

// Every value as it stands in memory.
struct Words {
    std::vector<std::uint64_t> list;
    template<class T> void add(T value) {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        std::uint64_t word = 0;
        std::memcpy(&word, &value, sizeof value);
        list.push_back(word);
    }
    template<class... T> void operator()(T... values) { (add(values), ...); }
};

void write_report(Words& out, const BacktestEngine& engine) {
    struct Held {
        ReportC c{};
        ~Held() { BacktestEngine::free_report(&c); }
    } held;
    engine.fill_report(&held.c);
    const auto& r = held.c;
    out(r.total_trades, r.trades_len, r.net_profit, r.input_bars_processed,
        r.script_bars_processed, r.equity_curve_len, r.broker_state_hash_len);
    std::vector<std::uint64_t> numbers((sizeof r.metrics + 7) / 8);
    std::memcpy(numbers.data(), &r.metrics, sizeof r.metrics);
    out.list.insert(out.list.end(), numbers.begin(), numbers.end());
    for (int i = 0; i < r.trades_len; ++i) {
        const auto& t = r.trades[i];
        out(t.entry_time, t.exit_time, t.entry_price, t.exit_price, t.pnl, t.pnl_pct, t.is_long,
            t.max_runup, t.max_drawdown, t.qty, t.commission, t.entry_bar_index,
            t.exit_bar_index, t.open_at_end, t.entry_commission);
    }
    for (std::int64_t i = 0; i < r.equity_curve_len; ++i)
        out(r.equity_curve[i].time_ms, r.equity_curve[i].equity, r.equity_curve[i].open_profit);
}

struct Script;

struct Case {
    const char* name;
    void (Script::*orders)(int bar, double close);
    const std::vector<Bar>* bars;
    source::PineStrategyConfig settings = {};
    bool rests = true;  // most of its bars have to go by together
    bool hours = false; // the symbol trades from 9:30 to 16:00 in New York
    bool rates = false; // the account's currency has a rate of its own that changes
    rlim_t room = 0;    // it writes its report to a file as it goes on, of at most so many bytes
    bool plots = false; // a plot and a mark of it are recorded
    int opens = 0;      // a selected window opens ahead of this bar
    bool leave = false; // its closed trades leave the memory once they stand in the file
};

// A report file grows by so many bytes at a time.
constexpr rlim_t one_window = 65536, plenty = rlim_t{1} << 30;

struct Script final : source::PineStrategyHost {
    Script(const Case& of, bool hears_inputs, int each)
        : orders_(of.orders), hears_(hears_inputs), every_(each) {
        set_syminfo_mintick(.01);
        set_syminfo_timezone(of.hours ? "America/New_York" : "UTC");
        set_syminfo_session(of.hours ? "0930-1600" : "24x7");
        configure_pine_strategy(of.settings);
        set_trace_enabled(of.room != 0);
        declare_outputs(1, 1);
        set_outputs_enabled(of.plots);
        if (!of.rates) return;
        std::vector<std::int64_t> from;
        std::vector<double> rate;
        for (int k = 0; k < 15; ++k) {
            from.push_back(of.bars->front().timestamp + k * 37 * minute);
            rate.push_back(31.0 + k % 4 * .25);
        }
        if (!set_account_currency_fx_series(from.data(), rate.data(), static_cast<int>(from.size())))
            throw std::runtime_error("the rates were refused");
    }

    void on_source_bar(const Bar& bar) override {
        // As generated code does it. None of it is a question to the run.
        if (outputs_enabled_) {
            if (bar_index_ == 0) output_run_begin();
            output_bar(bar.timestamp, chart_time_close());
            output_value(0, bar.close);
            if (bar.close > bar.open) output_event(0, bar.close, "up");
        }
        last_together = NativeExecutionConsumerProbe::in_stretch(run_);
        trace("close", bar.close);
        look(bar);
        const int at = pine_bar_index();
        // The first input takes the call away again.
        if (hears_ && at == 0)
            NativeExecutionConsumer::bound(*this).declare_hook(NativeExecutionConsumer::HostHook::Input, true);
        (this->*orders_)(at, bar.close);
        // Nothing that it has done so far was a question to the run.
        together += NativeExecutionConsumerProbe::in_stretch(run_);
        if (every_ && at % every_ == every_ - 1) ask(at / every_ % questions);
    }
    void snapshot_script_state() override { ++kept_; }

    // Behind its end.
    std::vector<std::uint64_t> ending() {
        Words out;
        const auto state = native_state();
        out(state.kind, state.completion, state.failure.code, state.failure.operation,
            state.failure.ordinal, last_run_status(), seen.size(), bars_in_market_, trade_count());
        for (const char letter : last_error()) out(letter);
        told.clear();
        for (int i = 0; i < reads; ++i) ask(i);
        for (const auto& answer : told) out.list.insert(out.list.end(), answer.begin(), answer.end());
        return std::move(out.list);
    }

    void nothing(int, double) {}
    void holds(int bar, double) {
        if (bar == 5) strategy_entry("L", true, none, none, 2);
    }
    // Its stop and its goal are far away.
    void waits(int bar, double close) {
        if (bar == 5) strategy_entry("L", true);
        if (bar == 6) strategy_exit("X", "L", close * 2, close / 2);
    }
    void repeats_its_exit(int bar, double) {
        if (bar == 5) strategy_entry("L", true);
        strategy_exit("X", "L", 200, 50);
    }
    // No bar goes so far.
    void moves_its_exit(int bar, double close) {
        if (bar == 5) strategy_entry("L", true);
        strategy_exit("X", "L", close + 1, close - 1);
    }
    // Between a stop and a goal, up and down in turn.
    void trades(int bar, double) {
        const double held = signed_position_size();
        if (held == 0) {
            guarded_ = false;
            if (bar % 20 == 3) {
                buys_ = !buys_;
                strategy_entry(buys_ ? "L" : "S", buys_);
            }
        } else if (!std::exchange(guarded_, true)) {
            const double entered = position_avg_price(), way = held > 0 ? .2 : -.2;
            strategy_exit("X", held > 0 ? "L" : "S", entered + way, entered - way);
        }
    }
    // An entry waits on either side of the price.
    void straddles(int bar, double close) {
        if (bar % 100 != 3) return;
        strategy_close_all();
        strategy_entry("L", true, none, close + .3);
        strategy_entry("S", false, none, close - .3);
    }
    void trades_within_a_limit(int bar, double close) {
        if (bar == 0) set_pine_risk_max_drawdown(1, false);
        trades(bar, close);
    }
    // Rules that never bite, stated anew at every bar.
    void states_its_rules(int bar, double close) {
        set_pine_risk_max_drawdown(50, true);
        set_pine_risk_max_intraday_loss(20, true);
        set_pine_risk_max_intraday_filled_orders(500);
        trades(bar, close);
    }
    // Has a new hour, day or week begun, where do they begin and end, and is the market open?
    void asks_the_calendar(int, double) {
        const auto now = current_bar_.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        Words out;
        for (const std::string period : {"60", "D", "3D", "W"})
            out(tf_change(prev_bar_timestamp_, now, period, zone, hours),
                pine_time(now, period, "", "", script_tf_, zone, hours),
                pine_time_close(now, period, "", "", script_tf_, zone, hours),
                pine_time_offset(now, 1, period, "", "", 0, false));
        out(pine_time(now, script_tf_, "0930-1600", "America/New_York", script_tf_, zone, hours),
            time_close(), static_cast<bool>(session_ismarket_), static_cast<bool>(session_isfirstbar_),
            static_cast<bool>(session_islastbar_));
        told.push_back(std::move(out.list));
    }
    // From then on it is called at the openings too, and it keeps its state ahead of a
    // calculation behind a fill.
    void turns_to_its_fills(int bar, double close) {
        if (bar == 100) config_.calc_on_order_fills = true;
        trades(bar, close);
    }
    void throws(int bar, double close) {
        trades(bar, close);
        if (bar == 150) throw std::runtime_error("the script's own");
    }
    void aborts(int bar, double close) {
        trades(bar, close);
        if (bar == 150) request_abort();
    }

    int together = 0;
    bool last_together = false;
    std::size_t gone = 0; // so many of its closed trades have left the memory
    std::vector<std::vector<std::uint64_t>> seen, told;

private:
    // What a script reads at any bar.
    void look(const Bar& bar) {
        Words now;
        now(bar.open, bar.high, bar.low, bar.close, bar.volume, bar.timestamp, current_bar_.timestamp,
            bar_index_, pine_bar_index(), pine_last_bar_index(), barstate_islast_, prev_bar_timestamp_,
            history_advances_new_bar(), last_bar_dual_entry_path(), kept_);
        now(signed_position_size(), position_avg_price(), open_profit(bar.close), current_equity(),
            net_profit(), gross_profit(), gross_loss(), max_runup_percent(), max_drawdown_percent(),
            trade_count(), count_wintrades(), count_losstrades());
        now(open_trade_profit(0), open_trade_profit_percent(0), open_trade_size(0),
            open_trade_commission(0), open_trade_entry_price(0), open_trade_entry_time(0),
            open_trade_entry_bar_index(0));
        now(gone = trades_.base());
        seen.push_back(std::move(now.list));
    }

    static constexpr int reads = 8, questions = reads + 1;

    void ask(int what) {
        Words out;
        // An answer that is thrown is one too.
        try {
            answer(what, out);
        } catch (const std::exception& e) {
            for (const char letter : std::string(e.what())) out(letter);
        }
        told.push_back(std::move(out.list));
    }

    void answer(int what, Words& out) {
        switch (what) {
        case 0: return out(open_trade_max_runup(0), open_trade_max_drawdown(0));
        case 1: return out(open_trade_max_runup_percent(0), open_trade_max_drawdown_percent(0));
        case 2: return out(broker_state_hash());
        case 3: return out(native_continuation_hash());
        case 4: {
            const auto state = native_state();
            return out(state.kind, state.phase, state.consumed_high_water, state.decision_floor_ms);
        }
        case 5: {
            const auto point = current_execution_point();
            if (!point) return;
            const auto& at = point->decision.coordinate;
            return out(point->price, point->quote_kind, point->quote_origin_ordinal, at.ordinal,
                       at.interval_index, at.open_ms, at.effective_time_ms, at.path_phase);
        }
        case 6: return write_report(out, *this);
        case 7: return out(static_cast<bool>(session_ismarket_), static_cast<bool>(session_isfirstbar_),
                           static_cast<bool>(session_islastbar_), pending_order_count());
        default: // An order that no price reaches, and the next time it goes.
            if (std::exchange(sent_, !sent_)) strategy_cancel("far");
            else strategy_order("far", true, 1, 1.0);
            return out(pending_order_count());
        }
    }

    const NativeExecutionConsumer& run_ = NativeExecutionConsumer::bound(*this);
    void (Script::*orders_)(int, double);
    const bool hears_;
    const int every_;
    int kept_ = 0; // so often it was asked to keep its state
    bool guarded_ = false, buys_ = false, sent_ = false;
};

// Prices in hundredths that wander.
template<class Open>
std::vector<Bar> feed(int count, std::int64_t at, Open open) {
    std::mt19937 random(20241223);
    const auto up_to = [&](unsigned most) { return static_cast<int>(random() % (most + 1)); };
    std::vector<Bar> bars;
    int close = 10000;
    for (; static_cast<int>(bars.size()) < count; at += minute) {
        if (!open(at)) continue;
        const int from = close;
        close += up_to(12) - 6;
        const int high = std::max(from, close) + up_to(3);
        const int low = std::min(from, close) - up_to(3);
        bars.push_back({from / 100., high / 100., low / 100., close / 100., 1. + up_to(9), at});
    }
    return bars;
}

void fail(const Case& of, int every, const char* what, std::size_t at) {
    ++failures;
    std::printf("FAIL %s, a question every %d bars: %s (%zu)\n", of.name, every, what, at);
}

using Rows = std::vector<std::vector<std::uint64_t>>;

std::size_t first_other(const Rows& a, const Rows& b) {
    std::size_t at = 0;
    while (at < a.size() && at < b.size() && a[at] == b[at]) ++at;
    return at;
}

void compare(const Case& of, int every) {
    Script script(of, false, every), called(of, true, every);
    const auto& bars = *of.bars;
    const int count = static_cast<int>(bars.size());
    const acceptance_sink::File file, other;
    const auto run = [&](Script& one, const acceptance_sink::File& into) {
        std::optional<cr150_w1::FileSizeLimit> limit;
        if (of.room) {
            into.install(one, of.leave);
            limit.emplace(of.room);
        }
        if (of.opens) {
            const pf_selected_window_config_v1 window{sizeof window, 1, bars[of.opens].timestamp,
                                                      bars.back().timestamp + minute};
            if (strategy_set_selected_window_v1(static_cast<BacktestEngine*>(&one), &window))
                throw std::runtime_error("the window was refused");
        }
        one.run(bars.data(), count, "1", "1");
    };
    run(script, file);
    run(called, other);
    const auto bar = first_other(script.seen, called.seen), row = first_other(script.told, called.told);
    if (bar != script.seen.size() || bar != called.seen.size()) fail(of, every, "another reading", bar);
    if (row != script.told.size() || row != called.told.size()) fail(of, every, "another answer", row);
    if (script.ending() != called.ending()) fail(of, every, "another run is left", 0);
    // A run that is over writes its last rows when it is asked for its report.
    if (of.room && file.bytes() != other.bytes()) fail(of, every, "another file", 0);
    if (called.together) fail(of, every, "bars with a call at the input went by together", 0);
    if (every) return;
    std::printf("%s: %d of %d bars went by together, %d trades\n", of.name, script.together, count,
                script.trade_count());
    if (of.rests && 2 * script.together < count) fail(of, every, "most bars went the ordinary way", 0);
    if (of.orders == &Script::trades && !script.trade_count()) fail(of, every, "nothing was traded", 0);
    if (of.leave && of.orders == &Script::trades && !script.gone)
        fail(of, every, "no closed trade left the memory", 0);
    // Else this looks at nothing.
    if (of.room == one_window && (script.seen.size() == bars.size() || !script.last_together))
        fail(of, every, "its file wasn't full in the middle of quiet bars", script.seen.size());
}

void run_all() {
    // Over midnight, and three days of a stock.
    const auto minutes = feed(700, monday + day - 240 * minute, [](std::int64_t) { return true; });
    const auto listed = feed(1170, monday + day, [](std::int64_t at) {
        const auto of_day = at % day / minute;
        return of_day >= 870 && of_day < 1260;
    });
    const auto many = feed(2000, monday, [](std::int64_t) { return true; });
    source::PineStrategyConfig plain, on_close, on_fills, with_fees;
    on_close.process_orders_on_close = true;
    on_fills.calc_on_order_fills = true;
    with_fees.commission_value = .05;
    with_fees.slippage = 1;
    // The same for a script that never reads its closed trades by their number: at every bar the
    // run asks whether some of them may go into the file.
    const auto leaves = [](Case of) {
        of.leave = true;
        if (!of.room) of.room = plenty;
        return of;
    };
    const std::vector<Case> cases{
        {"nothing", &Script::nothing, &minutes},
        {"holds", &Script::holds, &minutes, with_fees},
        {"waits", &Script::waits, &minutes},
        {"repeats its exit", &Script::repeats_its_exit, &minutes},
        {"moves its exit", &Script::moves_its_exit, &minutes},
        {"trades", &Script::trades, &minutes, with_fees},
        {"straddles", &Script::straddles, &minutes},
        {"trades at the close", &Script::trades, &minutes, on_close},
        // An order of its own waits for each round on the close.
        {"moves its exit at the close", &Script::moves_its_exit, &minutes, on_close},
        {"straddles at the close", &Script::straddles, &minutes, on_close},
        {"calculates behind fills", &Script::trades, &minutes, on_fills},
        {"turns to its fills", &Script::turns_to_its_fills, &minutes},
        {"within a limit", &Script::trades_within_a_limit, &minutes, with_fees},
        {"states its rules", &Script::states_its_rules, &minutes, with_fees},
        {"asks the calendar", &Script::asks_the_calendar, &minutes},
        {"asks the calendar in hours", &Script::asks_the_calendar, &listed, plain, true, true},
        {"in hours", &Script::trades, &listed, with_fees, true, true},
        {"at rates", &Script::trades, &minutes, with_fees, true, false, true},
        {"holds at rates", &Script::holds, &minutes, with_fees, true, false, true},
        {"throws", &Script::throws, &minutes, plain, false},
        {"aborts", &Script::aborts, &minutes, plain, false},
        {"into a file", &Script::trades, &minutes, with_fees, true, false, false, plenty},
        {"into a file that is full", &Script::holds, &many, plain, true, false, false, one_window},
        {"with its plots", &Script::trades, &minutes, with_fees, true, false, false, plenty, true},
        leaves({"its trades leave", &Script::trades, &minutes, with_fees}),
        leaves({"its trades leave at the close", &Script::trades, &minutes, on_close}),
        leaves({"its trades leave behind fills", &Script::trades, &minutes, on_fills}),
        leaves({"its trades leave in hours", &Script::trades, &listed, with_fees, true, true}),
        leaves({"its trades leave, plots", &Script::trades, &minutes, with_fees, true, false, false, plenty, true}),
        leaves({"its trades leave, a full file", &Script::holds, &many, plain, true, false, false, one_window}),
        // Most of its bars lie in the window, and most ahead of it.
        {"in a window", &Script::trades, &minutes, with_fees, true, false, false, 0, false, 200},
        {"in a late window, into a file", &Script::trades, &minutes, with_fees, true, false, false, plenty, false, 500},
        {"in a late window at the close", &Script::trades, &minutes, on_close, true, false, false, 0, false, 500},
        leaves({"its trades leave a window", &Script::trades, &minutes, with_fees, true, false, false, 0, false, 200}),
    };
    for (const auto& of : cases)
        for (const int every : {0, 2, 3, 7, 50}) compare(of, every);
}
}  // namespace

int main() {
    run_all();
    std::printf("%d failures\n", failures);
    return failures != 0;
}
