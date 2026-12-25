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

// With the hours 1500-0500,0845-1345 a trading day opens with the night on the trading date before its own
// (docs/pages/timeframes.md). So by the usual hours Friday's evening is Monday's. A list of all trading days can
// have the Saturday, and then that evening is the Saturday's, and Monday opens on the Saturday's. A Monday can have
// hours of its own as well (add_session_correction). They tell when Monday trades and nothing about the Saturday.
// Where they only repeat what the list says, every bar shows what it shows without them. Monday can also close
// early, or open late without its night. The bars up to the Saturday's close still show the same. Above all the
// Saturday ends its week, also for a request with lookahead, which would show the next week's prices on it
// otherwise. The dates and the prices are made up: a row trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp january(int day) { return native_calendar::native_civil_days(2030, 1, day); }
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }

constexpr int evening = 900, night_ends = 1740, opens = 525, closes = 825;  // in minutes from midnight
constexpr Stamp saturday = january(12), monday = january(14);
constexpr Stamp first = january(7), last = january(18), listed_from = january(1), listed_until = january(31);
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5 || date == saturday; }
constexpr Stamp before(Stamp date) {
    do --date;
    while (!trades(date));
    return date;
}

// How that Monday trades, by the list and by its own hours. Its night opens two dates before it, on the Saturday.
struct Own {
    const char* name;
    const char* hours;
    bool night;
    int opens, closes;
    bool all_bars;  // whether every bar is compared, or those up to the Saturday's close
};
constexpr Own mondays[]{{"the usual hours", "1500F2-0500F1,0845-1345", true, opens, closes, true},
                        {"an early close", "1500F2-0500F1,0845-1200", true, opens, 720, false},
                        {"a late opening without the night", "0930-1345", false, 570, closes, false}};

constexpr const char* names[]{"the week with lookahead", "its time", "the last whole week", "the day with lookahead",
                              "time(\"D\")", "time_close(\"D\")", "time_tradingday", "time_close(\"W\")"};
using Reads = std::array<Stamp, std::size(names)>;

struct Reader final : source::PineStrategyHost {
    std::vector<Reads> reads;  // by chart bar
    std::vector<Stamp> bars;   // and when each one opens

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, true, false);
        register_security_eval(1, "W", input_tf_, false, false);
        register_security_eval(2, "D", input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto price = static_cast<Stamp>(bar.close);
        if (id == 0) now_[1] = bar.timestamp;
        if (id == 0) now_[0] = price;
        else if (id == 2) now_[3] = price;
        else if (complete) now_[2] = price;
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const Stamp at = bar.timestamp;
        now_[4] = pine_time(at, "D", "", "", session_timeframe(), zone, hours);
        now_[5] = pine_time_close(at, "D", "", "", session_timeframe(), zone, hours);
        now_[6] = pine_time_tradingday_calendar(at);
        now_[7] = pine_time_close(at, "W", "", "", session_timeframe(), zone, hours);
        reads.push_back(now_);
        bars.push_back(at);
    }

private:
    Reads now_{};
};

bool check(const Own& told, const char* chart, bool official) {
    std::vector<SessionDates::value_type> list;
    std::vector<Bar> rows, days;
    for (Stamp date = listed_from; date <= listed_until; ++date) {
        if (!trades(date)) continue;
        const Own& own = date == monday ? told : mondays[0];
        const Stamp night = local(before(date), evening), part = local(date, own.opens);
        const Stamp opened = own.night ? night : part, closed = local(date, own.closes);
        list.emplace_back(opened, closed);
        if (date < first || date > last) continue;
        const auto trade = [&](Stamp from, Stamp until) {
            for (Stamp at = from; at < until; at += 15 * minute) {
                const auto number = static_cast<double>(rows.size());
                rows.push_back({number, number, number, number, 1, at});
            }
        };
        const auto begin = rows.size();
        if (own.night) trade(night, local(before(date), night_ends));
        trade(part, closed);
        // The exchange's bar has its rows, and it is stamped at midnight in UTC, between the night and the day.
        const double from = rows[begin].open, until = rows.back().close;
        days.push_back({from, until, from, until, until - from + 1, date * 1440 * minute});
    }
    const auto last_row = [&](Stamp date) {
        const auto behind = std::lower_bound(rows.begin(), rows.end(), local(date, closes),
            [](const Bar& row, Stamp at) { return row.timestamp < at; });
        return static_cast<Stamp>(behind - rows.begin()) - 1;
    };
    const Stamp first_week = last_row(saturday), second_week = last_row(last);

    const auto name = std::string(told.name) + ", chart " + chart + (official ? ", beside the exchange's days" : "");
    Reader usual, own;
    for (Reader* const reader : {&usual, &own}) {
        reader->set_syminfo_timezone("Etc/GMT-8");
        reader->set_syminfo_session("1500-0500,0845-1345:23456");
        bool taken = reader->set_symbol_calendar(list);
        if (reader == &own) taken = reader->add_session_correction(20300114, told.hours) && taken;
        if (official)
            taken = reader->set_native_security_feed("1D", days.data(), static_cast<int>(days.size())) && taken;
        if (taken) reader->run(rows.data(), static_cast<int>(rows.size()), "15", chart);
        if (taken && !reader->last_run_status() && reader->last_error().empty() && !reader->reads.empty()
            && reader->bars == usual.bars) continue;
        std::cerr << "NOT COMPARED [" << name << (reader == &own ? ", with hours of its own" : "") << "]: "
                  << usual.bars.size() << " and " << reader->bars.size() << " chart bars, '" << reader->last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t n = 0; n < std::size(names); ++n)
        for (std::size_t i = 0; i < own.reads.size(); ++i) {
            if (!told.all_bars && own.bars[i] >= local(saturday, closes)) break;
            const Stamp want = n ? usual.reads[i][n]
                : own.bars[i] < local(saturday, closes) ? first_week : second_week;
            if (own.reads[i][n] == want && usual.reads[i][n] == want) continue;
            std::cerr << "FAIL [" << name << "] " << names[n] << " on chart bar " << i + 1 << " of "
                      << own.reads.size() << ": expected " << want << ", got " << own.reads[i][n]
                      << " with Monday's own hours and " << usual.reads[i][n] << " without them\n";
            ok = false;
            break;  // the first one says it
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Own& told : mondays)
        for (const char* chart : {"15", "1D"})
            for (const bool official : {false, true}) ok &= check(told, chart, official);
    return ok ? 0 : 1;
}
