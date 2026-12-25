#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// A file can stamp each daily bar at the close in front of its day, a Monday's on the Sunday, an hour before the market
// opens again: such a bar counts "for the session that opens next" (docs/pages/mtf.md). The exchange's own weeks and
// months can end before the chart does. Then the days behind them make weeks and months of their own, and the last one
// on the file has no more days than it had: with lookahead a day shows its own week and month and nothing behind it,
// without lookahead the last one that is over. The file ends with February, March begins with a Saturday, and the
// first bar of March has the stamp of a Sunday, whether a list of all trading days says that nothing trades there or
// that Sunday is told as a day off. The dates and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }

// From a Monday to a Wednesday, and the last date on the exchange's file.
constexpr Stamp first = on(1, 6), last = on(3, 19), on_file = on(2, 28);
// January begins before the bars do. A month that began before the data "reads na until the first whole one has closed"
// (CHANGELOG.md), so without lookahead nothing shows of it.
constexpr std::size_t from = 25;

struct Hours {
    const char* text;
    int closes;  // in minutes from midnight; they open an hour later on the day before
};

constexpr const char* timeframes[]{"W", "M"};
// Names the week or the month of a date.
Stamp period(std::size_t request, Stamp date) {
    return request ? static_cast<Stamp>(native_calendar::native_civil_date(date).month) : (date + 3) / 7;
}

struct Shown {  // the numbers of a requested bar's first and last day, from 1 on
    int first = 0, last = 0;
    bool operator!=(const Shown& other) const { return first != other.first || last != other.last; }
};
std::string words(const Shown& bar) {
    return bar.last ? "the days " + std::to_string(bar.first) + " to " + std::to_string(bar.last) : "nothing";
}

struct Reader final : source::PineStrategyHost {
    std::vector<std::array<Shown, 4>> reads;  // on each day: each timeframe without lookahead and with it

    explicit Reader(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < 4; ++id) register_security_eval(id, timeframes[id / 2], input_tf_, id % 2 != 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id % 2 == 0 && !complete) return;
        now_[static_cast<std::size_t>(id)] = {static_cast<int>(bar.open), static_cast<int>(bar.close)};
    }
    void on_source_bar(const Bar&) override { reads.push_back(now_); }

    std::array<Shown, 4> now_{};
};

bool check(const Hours& hours, bool listed, bool at_midnight) {
    const auto opens = [&](Stamp date) { return ((date - 1) * 1440 + hours.closes + 60) * minute; };
    std::vector<Stamp> dates;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Bar> rows;
    for (Stamp date = on(1, 1); date <= on(5, 30); ++date) {
        if (!trades(date)) continue;
        list.emplace_back(opens(date), (date * 1440 + hours.closes) * minute);
        if (date < first || date > last) continue;
        dates.push_back(date);
        const auto number = static_cast<double>(dates.size());
        rows.push_back({number, number, number, number, 1, ((date - 1) * 1440 + hours.closes) * minute});
    }

    std::array<std::vector<Bar>, 2> files;
    std::vector<std::array<Shown, 4>> wanted(rows.size());
    for (std::size_t request = 0; request < files.size(); ++request) {
        Shown over;
        for (std::size_t begins = 0; begins < rows.size();) {
            auto next = begins + 1;
            while (next < rows.size() && period(request, dates[next]) == period(request, dates[begins])) ++next;
            const Shown whole{static_cast<int>(begins) + 1, static_cast<int>(next)};
            if (dates[begins] <= on_file) {
                const double open = whole.first, close = whole.last;
                files[request].push_back({open, close, open, close, close - open + 1,
                                          at_midnight ? dates[begins] * 1440 * minute : opens(dates[begins])});
            }
            const bool january = request == 1 && begins == 0;
            for (auto day = begins; day < next; ++day) {
                if (day + 1 == next && !january) over = whole;
                wanted[day][request * 2] = over;
                wanted[day][request * 2 + 1] = whole;
            }
            begins = next;
        }
    }

    Reader reader(hours.text);
    bool taken = listed ? reader.set_symbol_calendar(list) : reader.add_session_holiday(20310302);
    for (std::size_t request = 0; request < files.size(); ++request)
        taken = reader.set_native_security_feed(timeframes[request], files[request].data(),
                                                static_cast<int>(files[request].size())) && taken;
    if (taken) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const auto name = std::string("hours ") + hours.text
        + (listed ? ", all days listed" : ", a Sunday told as a day off") + ", the file stamped "
        + (at_midnight ? "at midnight" : "at the opening");
    if (!taken || reader.last_run_status() || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars and no error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t id = 0; id < 4; ++id) {
        for (std::size_t day = from; day < rows.size(); ++day) {
            // The data end inside the last week and the last month: neither is over on the last day.
            const auto want = wanted[day][id], got = reader.reads[day][id];
            if (id % 2 == 0 && day + 1 == rows.size()) continue;
            if (!(want != got)) continue;
            ok = false;
            std::cerr << "FAIL " << name << ", \"" << timeframes[id / 2] << '"' << (id % 2 ? " with lookahead" : "")
                      << " on day " << day + 1 << " of " << rows.size() << ": expected " << words(want) << ", got "
                      << words(got) << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Hours& hours : {Hours{"1800-1700", 1020}, Hours{"1700-1600:23456", 960}})
        for (const bool listed : {true, false})
            for (const bool at_midnight : {false, true}) ok &= check(hours, listed, at_midnight);
    return ok ? 0 : 1;
}
