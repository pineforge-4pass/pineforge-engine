#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart of days can be run from bars that are stamped at their own closes. On hours that leave no close between two
// days the next day opens at the very stamp of the one before it. Still a day "holds what trades from the one to the
// other and nothing of the next day, in every request: in shorter and longer bars, in an array, for another symbol and
// inside another request" (docs/pages/mtf.md). So a request for two days with lookahead shows both of them from the
// first one on, and a request for the days of another symbol inside it has read the second one by then, as with each
// bar stamped at its opening. The dates and the prices are made up: the days count from 1 on, and each trades at its
// number.
//
// The run can also name each Friday of its data off. Then no bar has the stamp of a Friday's close, and the last one in
// front of a weekend is Thursday's. It ends at its stamp all the same: a plain request for the days of the other symbol
// shows the day that is over by then, and not the next one.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int days = 40;  // the weekdays from Monday, 1 January 2029, on
// Five in the afternoon, five hours behind UTC: a day ends on its date and opens on the evening before.
constexpr Stamp five_on(std::int64_t date) {
    return (native_calendar::native_civil_days(2029, 1, 1) + date) * 86'400'000 + 22 * 3'600'000;
}
constexpr int date_of(int day) { return day / 5 * 7 + day % 5; }
constexpr Stamp opens(int day) { return five_on(date_of(day) - 1); }
constexpr Stamp closes(int day) { return five_on(date_of(day)); }

struct Script final : source::PineStrategyHost {
    std::vector<int> looks;  // by chart bar: the day of the other symbol

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        int day = 0;

        Made(Script& host, source::PineRuntimeSecurityCursor made) : script(host), cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                const int value = cursor.lookahead_on ? script.other() : static_cast<int>(bar.close);
                if (complete || cursor.lookahead_on) day = value;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    const bool plainly;  // whether the script asks for the other symbol itself, and not inside its request for two days

    explicit Script(bool plain) : plainly(plain) {
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session("1700-1700");
        runtime_contexts().enable_history();
    }

private:
    int read(const char* timeframe, const std::function<source::PineRuntimeSecurityCursor()>& make) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, timeframe, service.active_context()},
                                                  [&] { return std::make_unique<Made>(*this, make()); });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).day;
    }
    int other() {
        return read("D", [&] {
            return make_runtime_security_cursor(std::string("TEST:OTHER"), std::string("D"), false, false, false);
        });
    }
    void on_source_bar(const Bar&) override {
        const auto two_days = [&] { return make_runtime_security_cursor(std::string("2D"), true, false, false); };
        looks.push_back(plainly ? other() : read("2D", two_days));
    }
};

bool check(bool at_their_closes, bool fridays_off) {
    std::vector<Bar> chart, others;
    std::vector<Stamp> ends;
    Script script(fridays_off);
    bool taken = true;
    for (int day = 0; day < days; ++day) {
        if (fridays_off && day % 5 == 4) {
            const auto friday = native_calendar::native_civil_date(
                native_calendar::native_civil_days(2029, 1, 1) + date_of(day));
            const auto date = friday.year * 10000 + friday.month * 100 + friday.day;
            taken = script.add_session_holiday(static_cast<int>(date)) && taken;
            continue;
        }
        const auto price = static_cast<double>(others.size() + 1);
        others.push_back({price, price, price, price, 1, opens(day)});
        ends.push_back(closes(day));
        chart.push_back(others.back());
        if (at_their_closes) chart.back().timestamp = closes(day);
    }
    const auto name = std::string(at_their_closes ? "stamped at their own close" : "stamped at their opening")
        + (fridays_off ? ", each Friday off" : "");
    const int count = static_cast<int>(chart.size());
    const std::string symbol = "TEST:OTHER";
    if (taken && script.set_symbol_facts(symbol, "timezone", "Etc/GMT+5")
        && script.set_symbol_facts(symbol, "session", "1700-1700")
        && script.set_symbol_facts(symbol, "type", "futures")
        && script.set_symbol_feed(symbol, "1D", others.data(), ends.data(), count))
        script.run(chart.data(), count, "1D", "1D");
    if (!script.last_error().empty() || script.looks.size() != chart.size()) {
        std::cerr << "NOT COMPARED [bars " << name << "]: expected " << count << " bars and no error, got "
                  << script.looks.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    int wrong = 0;
    for (int bar = 0; bar < count; ++bar) {
        const int want = fridays_off ? bar + 1 : bar / 2 * 2 + 2, got = script.looks[static_cast<std::size_t>(bar)];
        if (got == want || wrong++) continue;
        std::cerr << "FAIL [bars " << name << "] on bar " << bar + 1 << ": expected the other symbol's day " << want
                  << ", got " << got << '\n';
    }
    if (wrong) std::cerr << "wrong on " << wrong << " of " << count << " bars\n";
    return !wrong;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool fridays_off : {false, true})
        for (const bool at_their_closes : {false, true}) ok &= check(at_their_closes, fridays_off);
    return ok ? 0 : 1;
}
