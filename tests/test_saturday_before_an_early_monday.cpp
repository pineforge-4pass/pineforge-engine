#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// With the hours 1500-0500,0845-1345 a trading day opens with a night on the trading date before its own. "A Saturday
// with hours of its own is one of these dates: Monday opens on its evening" (docs/pages/timeframes.md). Monday can have
// hours of its own as well, and with them its night can open there before the usual evening. Then "that evening is part
// of the date from its first bar on" (the same page). So on a chart of days or of weeks that the run joins from minutes
// the row with which Monday opens is the first one of its bar. It isn't the last one of the Saturday's, which would
// show a price of the next day, and a requested week with lookahead shows the next week from Monday's bar on. It is the
// same over history, at every tick of it, and live, and beside the exchange's own daily bars. The dates and the prices
// are made up: the k-th row trades at k, and its volume is 1.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// The 1st of January 2030 is a Tuesday. Two weeks are counted from Monday the 7th, so the third week begins a pair.
constexpr Stamp january(int day) { return native_calendar::native_civil_days(2030, 1, 1) + day - 1; }
constexpr Stamp first = january(7), saturday = january(19), monday = january(21), last = january(32);
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }
constexpr int evening = 900, night_ends = 1740, opens = 525, closes = 825;  // in minutes from midnight
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5 || date == saturday; }

struct Own {
    const char* hours;  // of the Monday. Its night opens two days before it, on the Saturday.
    int opens;          // and when, in minutes from midnight
};
constexpr Own mondays[]{{"1500F2-0500F1,0845-1345", 900}, {"1445F2-0500F1,0845-1345", 885}};

struct Tape {
    std::vector<Bar> rows, days;  // quarters of an hour, and the exchange's own daily bars, stamped at midnight
    std::vector<Stamp> dates;     // the trading date of each row
    std::size_t known = 0;        // the rows ahead of the Saturday's, with which a live run begins
};

Tape tape_of(const Own& own) {
    Tape tape;
    Stamp before = first - 3;  // the trading date before
    for (Stamp date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        if (date == saturday) tape.known = tape.rows.size();
        const auto low = static_cast<double>(tape.rows.size() + 1);
        const auto add = [&](Stamp on, int from, int until) {
            for (int at = from; at < until; at += 15) {
                const auto price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price, price, price, 1, local(on, at)});
                tape.dates.push_back(date);
            }
        };
        add(before, date == monday ? own.opens : evening, night_ends);
        add(date, opens, closes);
        const auto high = static_cast<double>(tape.rows.size());
        tape.days.push_back({low, high, low, high, high - low + 1, local(date, 0)});
        before = date;
    }
    return tape;
}

// The number of the day, the week or the two weeks that hold a date.
Stamp period_of(const std::string& timeframe, Stamp date) {
    const auto week = (date - first) / 7;
    return timeframe == "D" ? date : timeframe == "W" ? week : week / 2;
}

// The bar of that period, from the rows. It opens with its first one.
Bar bar_of(const Tape& tape, const std::string& timeframe, Stamp date) {
    Bar bar{};
    for (std::size_t i = 0; i < tape.rows.size(); ++i) {
        if (period_of(timeframe, tape.dates[i]) != period_of(timeframe, date)) continue;
        if (bar.volume == 0) bar = tape.rows[i];
        else {
            bar.high = bar.close = tape.rows[i].close;
            bar.volume += 1;
        }
    }
    return bar;
}

constexpr const char* asked[]{"D", "W", "2W"};
using Shown = std::array<Bar, std::size(asked)>;
enum class Way { history, ticks, live };

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;     // of the chart
    std::vector<Shown> shown;  // the requests with lookahead on each of them

    explicit Script(Way way) : way_(way) {
        if (way_ != Way::ticks) return;
        source::PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (way_ != Way::history) return;
        for (std::size_t i = 0; i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), asked[i], input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { now_[static_cast<std::size_t>(id)] = bar; }
    void on_source_bar(const Bar& bar) override {
        // At every tick the same bar comes again, the last time as it closes.
        if (!bars.empty() && bars.back().timestamp == bar.timestamp) {
            bars.pop_back();
            shown.pop_back();
        }
        bars.push_back(bar);
        shown.push_back(now_);
    }

    const Way way_;
    Shown now_{};
};

std::string text(const Bar& bar) {
    const auto minutes = bar.timestamp / minute + 8 * 60;
    const auto date = native_calendar::native_civil_date(minutes / 1440);
    return "rows " + std::to_string(static_cast<int>(bar.open)) + " to " + std::to_string(static_cast<int>(bar.close))
        + " from " + std::to_string(date.month) + '-' + std::to_string(date.day) + ' '
        + std::to_string(10000 + minutes % 1440 / 60 * 100 + minutes % 60).substr(1);
}

bool check(const Own& own, bool named, const std::string& chart, Way way, bool official) {
    const auto tape = tape_of(own);
    const auto hours = std::string("1500-0500,0845-1345") + (named ? ":23456" : "");
    const auto name = "Monday " + std::string(own.hours) + ", " + hours + ", a chart of " + chart
        + (way == Way::live ? ", live" : way == Way::ticks ? ", at every tick" : "")
        + (official ? ", beside the exchange's days" : "");
    Script script(way);
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("Etc/GMT-8");
    script.set_syminfo_session(hours);
    bool taken = script.add_session_correction(20300119, "1500-0500,0845-1345")
        && script.add_session_correction(20300121, own.hours)
        && (!official
            || script.set_native_security_feed("1D", tape.days.data(), static_cast<int>(tape.days.size())));
    if (way == Way::live) {
        taken = taken && script.stream_begin(tape.rows.data(), static_cast<int>(tape.known), "15", "1" + chart);
        for (auto i = tape.known; taken && i < tape.rows.size(); ++i)
            taken = script.stream_advance_time(tape.rows[i].timestamp) && script.stream_push_bar(tape.rows[i]);
        taken = taken && script.stream_end(false);
    } else if (taken) {
        script.run(tape.rows.data(), static_cast<int>(tape.rows.size()), "15", "1" + chart);
    }
    if (!taken || script.last_run_status() || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run without an error, got '" << script.last_error()
                  << "'\n";
        return false;
    }
    std::vector<Stamp> dates;  // the first one of each chart bar
    for (const auto date : tape.dates)
        if (dates.empty() || period_of(chart, dates.back()) != period_of(chart, date)) dates.push_back(date);
    bool ok = script.bars.size() == dates.size();
    if (!ok)
        std::cerr << "FAIL " << name << ": expected " << dates.size() << " chart bars, got " << script.bars.size()
                  << '\n';
    const auto compare = [&](const std::string& what, const Bar& got, const std::string& timeframe, Stamp date) {
        const auto want = bar_of(tape, timeframe, date);
        if (text(got) == text(want) && got.volume == want.volume) return true;
        std::cerr << "FAIL " << name << ": expected " << what << " with " << text(want) << ", got " << text(got)
                  << '\n';
        return ok = false;
    };
    // The first wrong one of a kind says it.
    for (std::size_t i = 0; i < std::min(dates.size(), script.bars.size()); ++i)
        if (!compare("the chart bar", script.bars[i], chart, dates[i])) break;
    for (std::size_t n = 0; way == Way::history && chart == "D" && n < std::size(asked); ++n)
        for (std::size_t i = 0; i < std::min(dates.size(), script.bars.size()); ++i)
            if (!compare('"' + std::string(asked[n]) + "\" on chart bar " + std::to_string(i + 1), script.shown[i][n],
                         asked[n], dates[i])) break;
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Own& own : mondays)
        for (const bool named : {true, false})
            for (const char* chart : {"D", "W"}) {
                for (const Way way : {Way::history, Way::ticks, Way::live}) ok &= check(own, named, chart, way, false);
                ok &= check(own, named, chart, Way::history, true);
            }
    return ok ? 0 : 1;
}
