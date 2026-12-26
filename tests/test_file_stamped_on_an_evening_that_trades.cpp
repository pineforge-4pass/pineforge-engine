#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// The exchange's own daily bars (strategy_set_native_security_feed) can be stamped on the evening before their
// dates: at the close of the hours or an hour behind it, where a stamp stands for the session "that opens next",
// or inside that evening's own hours, where "every stamp at that time stands for the next day"
// (docs/pages/mtf.md). A date that is off otherwise can trade in the evening alone, and another one can go on
// into the evening. The list of all trading days or hours of the date's own tell it, or nobody does and the rows
// alone show an evening of its own. Then that date trades at the stamp, and the bar is still the next day's. If
// the run took it for the date's own bar, a request for "D" would show the next day's close a day early. The next
// day can also open there itself. So the file reads the same as one that is stamped at the openings, with
// lookahead and without it, known before the run or made during it, on a chart of hours and on one of days that
// the run joins from them. This last one shows the file's stamps as its times, and there only the prices are
// compared. A file of four days has no Sunday's bar. Its other bars tell the same if they lie behind the hours.
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int day) { return native_calendar::native_civil_days(2030, 3, day); }

// Three weeks from Monday the 4th of March. Something trades on the evening of Wednesday the 13th.
constexpr Stamp first = on(4), last = on(22), wednesday = on(13), listed_until = on(29);

struct Market {
    const char* hours;
    int opens, closes, stamped;  // the hour of the evening before at which the file stamps its bars
    const char* regular;         // the regular hours of an extended chart, or null
};
constexpr Market markets[]{{"0900-1500", 9, 15, 15, nullptr},
                           {"0900-1500", 9, 15, 16, nullptr},
                           {"0400-2000", 4, 20, 18, nullptr},
                           {"0400-2000", 4, 20, 21, nullptr},
                           {"0400-2000", 4, 20, 20, "0900-1600"}};

// That Wednesday has two hours in the evening alone, or its day goes on for two hours, or Thursday's day opens at
// its close.
enum Evening { alone, goes_on, opens_thursday };
constexpr const char* evenings[]{"in the evening alone", "goes on", "ends where Thursday opens"};
enum Told { by_list, by_own_hours, by_nobody };
constexpr const char* tellers[]{" by the list", " by the date's own hours", ", told by nobody"};

// No row has the close of an official bar.
constexpr double official_close(Stamp date) { return 5000 + static_cast<double>(date - first); }

struct Read {
    Stamp time = 0;
    double close = 0;
};
constexpr const char* requests[]{"a request", "a request with lookahead", "a request made during the run",
                                 "a request with lookahead made during the run"};
using Reads = std::array<Read, std::size(requests)>;

struct Chart final : source::PineStrategyHost {
    std::vector<Reads> shown;  // by chart bar

    Chart() { runtime_contexts().enable_history(); }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int ahead : {0, 1}) register_security_eval(ahead, "D", input_tf_, ahead == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) now_[static_cast<std::size_t>(id)] = {bar.timestamp, bar.close};
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)] = {}; }
    void on_source_bar(const Bar&) override {
        while (made_.size() < 2) made_.push_back(make_runtime_security_cursor("D", made_.size() == 1, false, false));
        // Each one takes the rows that the run gives this chart bar, and then hears that they are all.
        const auto given = runtime_security_frontier();
        for (const std::size_t ahead : {std::size_t{0}, std::size_t{1}}) {
            const auto take = [&](const Bar& bar, bool complete) {
                if (complete || ahead == 1) now_[2 + ahead] = {bar.timestamp, bar.close};
            };
            for (auto row = fed_; row < given; ++row)
                made_[ahead].feed({runtime_contexts().row(row).value(), row, row + 1}, take, [] {});
            made_[ahead].feed({{}, given, given, false}, take, [] {});
        }
        fed_ = given;
        shown.push_back(now_);
    }

    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    Reads now_{};
};

struct Played {
    std::vector<Reads> shown;
    std::string error;
};

// The data have three weeks or, with `few_days`, the Tuesday to the Friday around that evening.
Played play(const Market& market, Evening evening, Told told, const std::string& chart, bool few_days,
            bool evening_before) {
    std::vector<SessionDates::value_type> list;
    std::vector<Bar> rows, official;
    std::int32_t own_date = 0;  // the one with other hours than usual
    std::string own;
    const auto written = [](int at) { return (at < 10 ? "0" : "") + std::to_string(at) + "00"; };
    for (Stamp date = few_days ? wednesday - 1 : first; date <= listed_until; ++date) {
        if ((date + 3) % 7 > 4) continue;
        int opens = market.opens, closes = market.closes;
        if (date == wednesday && evening == alone) opens = closes;
        if (date == wednesday && evening != opens_thursday) closes += 2;
        if (date == wednesday + 1 && evening == opens_thursday) {
            opens = closes - 24;
            closes -= 1;
        }
        if (closes != market.closes) {
            own_date = static_cast<std::int32_t>(20300304 + date - first);
            own = written((opens + 24) % 24) + '-' + written(closes);
        }
        list.emplace_back((date * 24 + opens) * hour, (date * 24 + closes) * hour);
        if (date > (few_days ? wednesday + 2 : last)) continue;
        for (int at = opens; at < closes; ++at) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, (date * 24 + at) * hour});
        }
        if (date == wednesday && evening == alone) continue;
        const double close = official_close(date);
        const Stamp stamp = evening_before ? (date - 1) * 24 + market.stamped : date * 24 + opens;
        official.push_back({close, close, close, close, 10, stamp * hour});
    }
    Chart script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    script.set_syminfo_type("stock");
    bool taken = !market.regular || (script.set_syminfo_string("session_kind", "extended")
        && script.set_syminfo_string("extended_hours", market.hours)
        && script.set_syminfo_string("regular_hours", market.regular));
    taken = taken
        && (told == by_nobody || (told == by_own_hours ? script.add_session_correction(own_date, own.c_str())
                                                       : script.set_symbol_calendar(list)))
        && script.set_native_security_feed("1D", official.data(), static_cast<int>(official.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    const bool ran = taken && !script.last_run_status() && script.last_error().empty();
    return {script.shown, ran ? "" : "refused: " + script.last_error()};
}

bool check(const Market& market, Evening evening, Told told, const std::string& chart, bool few_days) {
    const auto name = std::string(market.hours) + (market.regular ? ", regular hours told" : "") + ", stamped at "
        + std::to_string(market.stamped) + ":00 on the evening before, Wednesday " + evenings[evening] + tellers[told]
        + ", chart " + chart + (few_days ? ", a file of four days" : "");
    const auto wanted = play(market, evening, told, chart, few_days, false);
    const auto got = play(market, evening, told, chart, few_days, true);
    if (!wanted.error.empty() || !got.error.empty() || wanted.shown.empty()
        || wanted.shown.size() != got.shown.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << wanted.shown.size() << " chart bars, got "
                  << got.shown.size() << "; '" << wanted.error << "' '" << got.error << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request)
        for (std::size_t i = 0; i < got.shown.size(); ++i) {
            const Read &want = wanted.shown[i][request], &has = got.shown[i][request];
            if (want.close == has.close && (chart == "1D" || want.time == has.time)) continue;
            std::cerr << "FAIL " << name << ", " << requests[request] << " on chart bar " << i + 1 << " of "
                      << got.shown.size() << ": expected " << want.close << " of " << want.time << ", got "
                      << has.close << " of " << has.time << '\n';
            ok = false;
            break;  // the first one says it
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const auto evening : {alone, goes_on, opens_thursday})
            for (const Told told : {by_list, by_own_hours, by_nobody}) {
                if (told != by_list && market.regular) continue;  // the list tells it on an extended chart
                if (told == by_nobody && evening != alone) continue;
                for (const char* chart : {"60", "1D"}) {
                    ok &= check(market, evening, told, chart, false);
                    // Inside the hours only a Sunday's bar tells it.
                    if (market.stamped >= market.closes) ok &= check(market, evening, told, chart, true);
                }
            }
    return ok ? 0 : 1;
}
