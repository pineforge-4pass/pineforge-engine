#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// TradingView's own list of single days writes the hours of a short day and the word DAYOFF for a day on which the
// market was closed, as American shares were on 9 January 2025. "A date whose hours are the word DAYOFF is a day off"
// (docs/pages/timeframes.md). So a run that gets the word has the same values on every bar as one that has the date in
// session_holidays: through the setter, in a whole symbol record and among the facts of another symbol. Hours that
// can't be read are still refused. In the hours' own text a dated part with the word is one without hours.
//
// The prices are made up. The chart has bars of an hour from 16 December 2024 to 24 January 2025.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char *hours = "0930-1600", *zone = "Etc/GMT+5", *other = "TEST:B";
constexpr std::int32_t short_day = 20241224, mourning = 20250109;
const std::vector<std::int32_t> holidays{20241225, 20250101, 20250120};

constexpr Stamp first = native_calendar::native_civil_days(2024, 12, 16);
constexpr Stamp last = native_calendar::native_civil_days(2025, 1, 24);
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + 300 + minutes) * 60'000; }

std::int32_t written(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(day.year * 10000 + day.month * 100 + day.day);
}

bool trades(Stamp date) {
    return (date + 3) % 7 < 5 && written(date) != mourning
        && std::find(holidays.begin(), holidays.end(), written(date)) == holidays.end();
}

constexpr const char* requested[]{"D", "2D", "3D", "W", "M"};
constexpr int foreign = 2 * static_cast<int>(std::size(requested));
using Look = std::array<double, foreign + 1>;

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;    // by chart bar: the close that each request shows, without lookahead and with it
    SymInfo requested_symbol;  // as the request of the other symbol has it

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < foreign; ++id)
            register_security_eval(id, std::string(requested[id / 2]), input_tf_, id % 2 != 0, false);
        register_security_eval(foreign, std::string(other), std::string("D"), input_tf_, false, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == foreign) requested_symbol = syminfo_;
        if (complete || id % 2 != 0 || id == foreign) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back(now_); }

private:
    Look now_{};
};

// How a run hears of 9 January.
enum class Told { nothing, holiday, setter, record, facts };

bool play(Script& script, Told told, const char* word, const char* session = hours) {
    std::vector<Bar> rows;
    std::vector<pf_bar_t> days;  // of the other symbol
    std::vector<Stamp> closes;
    for (auto date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        const int close = written(date) == short_day ? 780 : 960;
        double price = 0;
        for (int minute = 570; minute < close; minute += 60) {
            price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at(date, minute)});
        }
        days.push_back({price, price, price, price, 1, at(date, 570)});
        closes.push_back(at(date, close));
    }
    const auto handle = static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(&script));
    const auto count = [](const auto& all) { return static_cast<int>(all.size()); };
    bool ready = strategy_set_symbol_feed(handle, other, "1D", days.data(), closes.data(), count(days)) == 0;
    const auto fact = [&](const char* name, const std::string& text) {
        ready = strategy_set_symbol_facts(handle, other, name, text.c_str()) == 0 && ready;
    };
    fact("session", hours);
    fact("timezone", zone);
    fact("session_corrections", std::to_string(short_day) + "=0930-1300");
    if (told == Told::facts) fact("session_corrections", std::to_string(mourning) + '=' + word);
    if (told == Told::holiday) fact("session_holidays", std::to_string(mourning));
    if (told == Told::record) {
        SymInfo symbol;
        symbol.type = "stock";
        symbol.timezone = zone;
        symbol.session = session;
        symbol.session_corrections = {{short_day, "0930-1300"}, {mourning, word}};
        symbol.session_holidays = holidays;
        if (ready) script.run(rows.data(), count(rows), "60", "60", {}, symbol);
    } else {
        script.set_syminfo_type("stock");
        script.set_syminfo_timezone(zone);
        script.set_syminfo_session(session);
        for (const auto date : holidays) ready = strategy_add_syminfo_session_holiday(handle, date) == 0 && ready;
        ready = strategy_add_syminfo_session_correction(handle, short_day, "0930-1300") == 0 && ready;
        if (told == Told::setter) ready = strategy_add_syminfo_session_correction(handle, mourning, word) == 0 && ready;
        if (told == Told::holiday || told == Told::facts)
            ready = strategy_add_syminfo_session_holiday(handle, mourning) == 0 && ready;
        if (ready) script.run(rows.data(), count(rows), "60", "60");
    }
    return ready && script.last_error().empty() && script.looks.size() == rows.size();
}

bool same(const char* name, const Script& script, const Script& expected) {
    for (std::size_t bar = 0; bar < expected.looks.size(); ++bar)
        for (std::size_t request = 0; request < expected.looks[bar].size(); ++request) {
            const auto want = expected.looks[bar][request], got = script.looks[bar][request];
            if (got == want) continue;
            std::cerr << "FAIL " << name << ": request " << request << " shows " << got << " on chart bar " << bar + 1
                      << ", and " << want << " with the date in session_holidays\n";
            return false;
        }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    const auto expect = [&](bool right, const std::string& what) {
        if (!right) std::cerr << "FAIL " << what << '\n';
        ok = ok && right;
    };
    const auto runs = [&](Script& script, const std::string& name, Told told, const char* word,
                          const std::string& session = hours) {
        const bool ran = play(script, told, word, session.c_str());
        expect(ran, name + ": expected a run, got '" + script.last_error() + "'");
        return ran;
    };
    Script expected, untold;
    runs(expected, "the date in session_holidays", Told::holiday, "");
    runs(untold, "the date untold", Told::nothing, "");
    expect(untold.looks != expected.looks, "the date makes no difference to any request");

    for (const char* const word : {"DAYOFF", "dayoff", " DayOff "})
        for (const Told told : {Told::setter, Told::record, Told::facts}) {
            Script script;
            const auto name = std::string("'") + word + "' "
                + (told == Told::setter ? "through the setter" : told == Told::record ? "in a symbol record"
                                                                                      : "for another symbol");
            if (!runs(script, name, told, word)) continue;
            ok = same(name.c_str(), script, expected) && ok;
            if (told != Told::facts) continue;
            const auto& lists = script.requested_symbol;
            const SessionCorrections short_days{{short_day, std::string("0930-1300")}};
            expect(lists.session_holidays == std::vector<std::int32_t>{mourning}
                       && lists.session_corrections == short_days, name + ": the request has other lists of dates");
        }

    for (const std::string typo : {"0930-13oo", "DAYOF", "DAY OFF", "DAYOFF 0930-1300"}) {
        Script script;
        const bool ran = play(script, Told::setter, typo.c_str());
        const auto why = "the hours '" + typo + "' of 20250109 can't be read";
        expect(!ran && script.last_error().find(why) != std::string::npos,
               '\'' + typo + "': expected a refusal that names it, got '" + script.last_error() + "'");
    }

    Script closed, by_word;
    const std::string before = "0930-1600#20250109/", behind = "#20250110/0930-1600";
    runs(closed, "a dated part without hours", Told::nothing, "", before + behind);
    runs(by_word, "a dated part with the word", Told::nothing, "", before + "DAYOFF" + behind);
    expect(by_word.looks == closed.looks, "a dated part with the word gives other values than one without hours");
    return ok ? 0 : 1;
}
