#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// The session flags read in a request are those of the requested bar, and the chart
// shows them as long as it shows that bar: with lookahead from the bar's first chart
// bar on, without it from the bar's last one on. Recorded on TradingView for
// session.isfirstbar in a request of "240" with lookahead on a 60-minute chart; the
// other flags and requests follow the same rule. The chart keeps its own flags. A live
// run shows what the run over all bars shows. The hours, dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, day = 24 * hour;
constexpr Stamp tuesday = 1'893'456'000'000;  // 1 January 2030, midnight in UTC
constexpr std::size_t days = 4;

struct Market {
    const char* hours;
    const char* kind;
    Stamp opens, closes;  // from midnight
};
constexpr Market regular{"0930-1600", "regular", 570 * minute, 960 * minute};
constexpr Market extended{"0400-2000", "extended", 240 * minute, 1200 * minute};

// For each chart bar of a day the requested bar that it shows: F is the first one of
// its day, L the last one and a dot one between them.
struct Row {
    const Market& market;
    const char* timeframe;
    bool lookahead;
    std::string shown;
};

// session.isfirstbar, session.islastbar, the same two with _regular, session.ismarket.
// No bar lies outside the hours, so the two pairs agree and every bar is in market.
std::string flags_of(char bar) { return bar == 'F' ? "10101" : bar == 'L' ? "01011" : "00001"; }

// The bar that has these flags, or the flags themselves if none has them.
std::string drawn(const std::string& flags) {
    for (const char bar : {'F', 'L', '.'})
        if (flags == flags_of(bar)) return std::string(1, bar);
    return '[' + flags + ']';
}

enum Asks { Registered, WhileItRuns, OtherSymbol };
constexpr const char* asks_names[]{"the chart's symbol", "the chart's symbol, asked while the script runs",
                                   "another symbol"};

class Reader final : public source::PineStrategyHost {
public:
    struct Look {
        std::string shown, own;  // what the chart bar shows of the request, and its own flags
    };
    std::vector<Look> looks;

    Reader(const Row& row, Asks asks) : row_(row), asks_(asks) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.market.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_ == Registered) register_security_eval(0, row_.timeframe, input_tf_, row_.lookahead, false);
        if (asks_ == OtherSymbol)
            register_security_eval(0, "TEST:B", row_.timeframe, input_tf_, row_.lookahead, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { shown_ = flags(bar.timestamp); }
    void on_source_bar(const Bar& bar) override {
        if (asks_ == WhileItRuns) {
            if (!cursor_) cursor_.emplace(make_runtime_security_cursor(row_.timeframe, row_.lookahead, false, false));
            const auto index = static_cast<std::uint64_t>(looks.size());
            cursor_->feed({bar, index, index + 1}, [&](const Bar& requested, bool) {
                source::PineRuntimeSecurityScope scope(*this, *cursor_);
                shown_ = flags(requested.timestamp);
            }, [] {});
        }
        looks.push_back({shown_, flags(bar.timestamp)});
    }
    std::string flags(Stamp open) const {
        std::string digits;
        for (const bool flag : {bool(session_isfirstbar_), bool(session_islastbar_),
                                bool(session_isfirstbar_regular_), bool(session_islastbar_regular_),
                                pine_session_ismarket(syminfo_.session, syminfo_.timezone, open)})
            digits += flag ? '1' : '0';
        return digits;
    }

    const Row& row_;
    const Asks asks_;
    std::string shown_;
    std::optional<source::PineRuntimeSecurityCursor> cursor_;
};

std::vector<Bar> bars_of(const Market& market, Stamp step) {
    std::vector<Bar> bars;
    for (std::size_t date = 0; date < days; ++date)
        for (auto at = market.opens; at < market.closes; at += step)
            bars.push_back({10, 10, 10, 10, 1, tuesday + static_cast<Stamp>(date) * day + at});
    return bars;
}

bool check(const Row& row, Asks asks, bool live) {
    const auto& market = row.market;
    const auto bars = bars_of(market, hour);
    const auto a_day = row.shown.size();
    Reader host(row, asks);
    bool ready = bars.size() == days * a_day && host.set_syminfo_string("tickerid", "TEST:A")
        && host.set_syminfo_string("session_kind", market.kind);
    if (asks == OtherSymbol) {
        const Stamp step = std::stoi(row.timeframe) * minute;
        const auto feed = bars_of(market, step);
        std::vector<Stamp> ends;
        for (const auto& bar : feed)
            ends.push_back(std::min(bar.timestamp + step, bar.timestamp - bar.timestamp % day + market.closes));
        ready = ready && host.set_symbol_facts("TEST:B", "timezone", "UTC")
            && host.set_symbol_facts("TEST:B", "session", market.kind)
            && host.set_symbol_facts("TEST:B", "trading_hours", market.hours)
            && host.set_symbol_feed("TEST:B", row.timeframe, feed.data(), ends.data(),
                                    static_cast<int>(feed.size()));
    }
    if (live) {
        ready = ready && host.stream_begin(bars.data(), static_cast<int>(a_day), "60", "60");
        for (auto i = a_day; ready && i < bars.size(); ++i) ready = host.stream_push_bar(bars[i]);
        ready = ready && host.stream_end(false);
    } else if (ready) {
        host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
        ready = !host.last_run_status();
    }

    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << " \"" << row.timeframe << (row.lookahead ? "\" with lookahead [" : "\" [")
                         << market.hours << "; " << asks_names[asks] << "; "
                         << (live ? "live" : "all bars at once") << "]: ";
    };
    if (!ready || !host.last_error().empty() || host.looks.size() != bars.size()) {
        say("NOT COMPARED") << "expected " << days * a_day << " bars without an error, got " << host.looks.size()
                            << ", '" << host.last_error() << "'\n";
        return false;
    }
    const std::string chart = 'F' + std::string(a_day - 2, '.') + 'L';
    bool ok = true;
    // The first day has no requested bar before it.
    for (std::size_t date = 1; date < days; ++date) {
        std::string shown, own;
        for (std::size_t k = 0; k < a_day; ++k) {
            const auto& look = host.looks[date * a_day + k];
            shown += drawn(look.shown);
            own += drawn(look.own);
        }
        if (shown == row.shown && own == chart) continue;
        say("FAIL") << "day " << date + 1 << " expected " << row.shown << ", the chart's own " << chart
                    << "; got " << shown << ", the chart's own " << own << '\n';
        ok = false;
    }
    return ok;
}

const std::vector<Row> rows{
    // 09:30 opens the day's first requested bar, 13:30 the second one. It ends at 16:00.
    {regular, "240", true, "FFFFLLL"},
    {regular, "240", false, "LLLFFFL"},
    // From 04:00 to 20:00 a day has four of them.
    {extended, "240", true, "FFFF........LLLL"},
    {extended, "240", false, "LLLFFFF........L"},
    // In the chart's own timeframe a chart bar shows the requested bar of its own time.
    {regular, "60", true, "F.....L"},
    {regular, "60", false, "F.....L"},
    {extended, "60", true, "F..............L"},
    {extended, "60", false, "F..............L"},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const auto asks : {Registered, WhileItRuns, OtherSymbol}) {
            ok &= check(row, asks, false);
            // A live run takes no bars of another symbol.
            if (asks != OtherSymbol) ok &= check(row, asks, true);
        }
    return ok ? 0 : 1;
}
