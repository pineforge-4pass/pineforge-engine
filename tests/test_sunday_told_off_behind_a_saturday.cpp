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

// The hours leave out a Sunday already, so telling the run that it is a day off changes nothing. That holds also where
// the Saturday in front of it trades and each daily bar is stamped when its day ends: "a Saturday that trades counts by
// its own bar, in its own month" (docs/pages/mtf.md). So a chart of one day or of several, and the weeks, months and
// several days that a script asks for, before the run and while it runs, are the same with that Sunday told and
// without it. On a chart of days the week and the month end with the Saturday, which is the last day of May. The dates
// and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp first = on(5, 1), last = on(6, 27), saturday = on(5, 31);  // from a Thursday to a Friday
constexpr int saturday_number = 23, sunday = 20310601;
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5 || date == saturday; }

struct Hours {
    const char* text;
    int opens, closes;  // in minutes from the midnight that begins the date
};

struct Days {
    int first = 0, last = 0;  // the numbers of a bar's first and last day, from 1 on
    bool operator!=(const Days& other) const { return first != other.first || last != other.last; }
};
Days days_of(const Bar& bar) { return {static_cast<int>(bar.open), static_cast<int>(bar.close)}; }
std::string words(const Days& days) {
    return days.last ? "the days " + std::to_string(days.first) + " to " + std::to_string(days.last) : "nothing";
}

// Each timeframe without lookahead and with it, first as the script's text has it, then made while the script runs.
constexpr const char* timeframes[]{"W", "M", "2D", "3D"};
constexpr std::size_t known = 8, asks = 2 * known;
constexpr bool ahead(std::size_t ask) { return ask % 2 != 0; }
constexpr const char* timeframe(std::size_t ask) { return timeframes[ask % known / 2]; }

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Days shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) shown = days_of(bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Look {
    Days chart;
    std::array<Days, asks> shown;
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;

    explicit Script(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("stock");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t ask = 0; ask < known; ++ask)
            register_security_eval(static_cast<int>(ask), timeframe(ask), input_tf_, ahead(ask), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto ask = static_cast<std::size_t>(id);
        if (complete || ahead(ask)) now_.shown[ask] = days_of(bar);
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t ask = known; ask < asks; ++ask) {
            const auto handle = service.get_or_create({1 + ask, timeframe(ask), service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe(ask), ahead(ask), false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_.shown[ask] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        now_.chart = days_of(bar);
        looks.push_back(now_);
    }

    Look now_;
};

std::vector<Look> play(const Hours& hours, const char* chart, bool listed, bool told, std::string& error) {
    const auto at = [](Stamp date, int minutes) { return (date * 1440 + minutes) * 60'000; };
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = on(4, 28); date <= on(8, 29); ++date) {
        if (!trades(date)) continue;
        list.emplace_back(at(date, hours.opens), at(date, hours.closes));
        if (date < first || date > last) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, at(date, hours.closes)});
    }
    Script script(hours.text);
    if ((listed && !script.set_symbol_calendar(list)) || (told && !script.add_session_holiday(sunday))) {
        error = "the days are refused";
        return {};
    }
    script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    error = script.last_error();
    if (script.last_run_status() && error.empty()) error = "the run failed";
    return script.looks;
}

bool check(const Hours& hours, const char* chart, bool listed) {
    const auto name = std::string("a chart of \"") + chart + "\", hours " + hours.text
        + (listed ? ", all days listed" : "");
    std::string error, told_error;
    const auto want = play(hours, chart, listed, false, error), got = play(hours, chart, listed, true, told_error);
    if (!error.empty() || !told_error.empty() || want.size() < 12 || got.size() != want.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected as many bars with the Sunday told and no error, got "
                  << want.size() << " without it and '" << error << "', " << got.size() << " with it and '"
                  << told_error << "'\n";
        return false;
    }
    bool ok = true;
    const auto fail = [&](std::size_t bar, const std::string& what, const Days& expected, const Days& shown) {
        std::cerr << "FAIL " << name << ", bar " << bar + 1 << ", " << what << ": expected " << words(expected)
                  << ", got " << words(shown) << '\n';
        ok = false;
    };
    const auto name_of = [](std::size_t ask) {
        return std::string("\"") + timeframe(ask) + '"' + (ahead(ask) ? " with lookahead" : "")
            + (ask < known ? "" : " made in the run");
    };
    for (std::size_t bar = 0; bar < want.size(); ++bar)
        if (want[bar].chart != got[bar].chart) {
            fail(bar, "the chart", want[bar].chart, got[bar].chart);
            break;
        }
    for (std::size_t ask = 0; ask < asks; ++ask)
        for (std::size_t bar = 0; bar < want.size(); ++bar)
            if (want[bar].shown[ask] != got[bar].shown[ask]) {
                fail(bar, name_of(ask), want[bar].shown[ask], got[bar].shown[ask]);
                break;
            }
    if (chart[0] != '1') return ok;
    constexpr Days week{saturday_number - 5, saturday_number}, month{1, saturday_number};
    for (const std::size_t ask : {std::size_t{1}, std::size_t{3}, known + 1, known + 3}) {
        const auto expected = ask % known == 1 ? week : month, shown = got[saturday_number - 1].shown[ask];
        if (expected != shown) fail(saturday_number - 1, name_of(ask) + " on the Saturday", expected, shown);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Hours& hours : {Hours{"0930-1600:23456", 570, 960}, Hours{"0930-1600", 570, 960},
                               Hours{"1800-1700", -360, 1020}})
        for (const char* chart : {"1D", "2D", "3D"})
            for (const bool listed : {false, true}) ok &= check(hours, chart, listed);
    return ok ? 0 : 1;
}
