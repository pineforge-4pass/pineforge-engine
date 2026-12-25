#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "Pine groups weeks from the year's first Monday" (docs/pages/upgrading-2.0.md), and a year can have 53 Mondays. Then
// its last week is alone in its bar of two or of four weeks. A share's week can also be stamped at midnight of its
// first date, ahead of its opening. Beside the exchange's own days and with a list of all trading days, a request with
// lookahead shows that bar on the lone week itself, as on a chart that is stamped at the openings. And it has the bar
// once: the week has a row, so its days are no bar in which the run has none. The same goes for a request that the
// script makes while it runs, and without lookahead.
//
// The dates and the prices are made up. A chart bar trades at its number, counted from 1, and so do all of its days. So
// a request for several weeks opens at the number of the first one and closes at that of the last one.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
// The year begins with a Monday, and the first date read is its 49th. The next year's first one is the 7th of January.
constexpr Stamp first = on(2029, 12, 3), last = on(2030, 2, 1), listed_until = on(2030, 2, 28);
constexpr Stamp off[]{on(2029, 12, 25), on(2030, 1, 1)};
constexpr int weeks = 9, lone = 4;  // the 53rd one, the weeks counted from 0

bool trades(Stamp date) {
    for (const Stamp one : off)
        if (one == date) return false;
    return (date + 3) % 7 < 5;  // Monday is 0 there
}

// The first week of the `together` ones that hold `week`, and the last one.
std::pair<int, int> held_by(int week, int together) {
    if (week == lone) return {lone, lone};
    const int from = week < lone ? 0 : lone + 1, begins = from + (week - from) / together * together;
    return {begins, begins + together - 1};
}

struct Market {
    const char *hours, *zone;
    int behind_utc, opens, closes;  // in minutes

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", 300, 570, 960}, {"0845-1345", "Etc/GMT-8", -480, 525, 825}};

enum class Stamped { opening, midnight, midnight_utc };
constexpr const char* stamped_names[]{"their openings", "midnight", "midnight in UTC"};

// What a request shows, and how many bars it has had so far.
struct Look {
    double open = 0, close = 0;
    int bars = 0;

    void take(const Bar& bar) { *this = {bar.open, bar.close, bars + 1}; }
    bool operator==(const Look& other) const {
        return open == other.open && close == other.close && bars == other.bars;
    }
};
std::ostream& operator<<(std::ostream& out, const Look& look) {
    return out << look.open << " to " << look.close << " in bar " << look.bars;
}

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Look look;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) look.take(bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

constexpr int counts[]{2, 4};
// Asks for both with lookahead, on the even places, and without it: first in its text, then while it runs.
constexpr std::size_t in_text = 4;
struct Script final : source::PineStrategyHost {
    using Looks = std::array<Look, 2 * in_text>;
    std::vector<Looks> looks;  // by chart bar

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("stock");
        runtime_contexts().enable_history();
    }

private:
    static std::string timeframe(std::size_t id) { return std::to_string(counts[id / 2]) + "W"; }
    Look made(std::size_t id) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({in_text + id, timeframe(id), service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe(id), id % 2 == 0, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).look;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < in_text; ++id)
            register_security_eval(static_cast<int>(id), timeframe(id), input_tf_, id % 2 == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 0) known_[static_cast<std::size_t>(id)].take(bar);
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t id = 0; id < in_text; ++id) known_[in_text + id] = made(id);
        looks.push_back(known_);
    }

    Looks known_{};
};

bool check(const Market& market, Stamped stamped) {
    std::vector<Bar> bars, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = first; date <= listed_until; ++date) {
        if (!trades(date)) continue;
        const Stamp opens = market.at(date, market.opens);
        list.emplace_back(opens, market.at(date, market.closes));
        if (date > last) continue;
        const Stamp stamps[]{opens, market.at(date, 0), date * 86'400'000};
        const double number = static_cast<double>((date - first) / 7 + 1);
        if (bars.empty() || bars.back().close != number)
            bars.push_back({number, number, number, number, 1, stamps[static_cast<int>(stamped)]});
        days.push_back({number, number, number, number, 1, opens});
    }
    const auto name = std::string("[") + market.hours + ", weeks at " + stamped_names[static_cast<int>(stamped)] + "] ";
    Script script(market);
    if (script.set_symbol_calendar(list)
        && script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size())))
        script.run(bars.data(), static_cast<int>(bars.size()), "1W", "1W");
    if (!script.last_error().empty() || script.looks.size() != weeks) {
        std::cerr << "NOT COMPARED " << name << "expected " << weeks << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t id = 0; id < 2 * in_text; ++id) {
        const int together = counts[id % in_text / 2];
        const bool ahead = id % 2 == 0;
        Look right;
        for (int week = 0; week < weeks; ++week) {
            // With lookahead a bar shows with its first week, without it with its last one.
            const auto [begins, ends] = held_by(week, together);
            if (week == (ahead ? begins : ends)) right = {begins + 1.0, ends + 1.0, right.bars + 1};
            const Look& shown = script.looks[static_cast<std::size_t>(week)][id];
            if (shown == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << '"' << together << "W\"" << (ahead ? " with lookahead" : "")
                      << (id < in_text ? "" : ", made while it runs") << ", first on chart bar " << week + 1
                      << ": expected " << right << ", got " << shown << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Stamped stamped : {Stamped::opening, Stamped::midnight, Stamped::midnight_utc})
            ok &= check(market, stamped);
    return ok ? 0 : 1;
}
