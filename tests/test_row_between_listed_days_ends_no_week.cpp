#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The list of all trading days (strategy_set_symbol_calendar) can leave out a holiday on which the market held a short
// session all the same. The chart has the rows of that session, and they lie between two days on the list. No such row
// ends a week or a month: without lookahead "a chart bar sees the last period that has ended by the chart bar's end"
// (docs/pages/mtf.md), and by the list a week and a month end with the last of their days on it.
//
// The exchange's own weeks and months can come from files (strategy_set_native_security_feed) that stamp each of them
// behind its opening, as at 01:00 where the market opens on the evening before. Then the period in progress was over
// with the first row of such a session, and from there on the request showed the close that this period had only later.
//
// The holiday can be the first weekday of its week, too. Its session is no week of its own then: the week has begun
// with it, and goes on with the first day on the list. Before, the request showed the close of that session until the
// week's end. The file stamps that week on the holiday, and at its end the request shows the close on file.
//
// The exchange's own days can come with it, each stamped where it opens. The day behind the holiday begins with the
// holiday's session there, while the list opens it behind that. A week opens with the first of its days, also where its
// stamp only names the holiday's date. Before, it opened with the list instead, no bar on file had the opening of the
// running week, and at its end the request showed the close of the week before for one more week.
//
// Such a stamp ends no day, also where the hours leave no close between two of them. The February on file has the
// opening price of the evening before its stamp, so it holds all of its first day, and January ends with the 31st. That
// is so in a file of two months, too. There January went on up to that stamp before, and its close showed a row late.
//
// A request in the script's text shows the same as one that the script makes while it runs. The dates and the prices
// are made up: each row trades at its number, and the files close half a point above the rows.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first = 21550;       // Monday, 1 January 2029, in days since 1970
constexpr int left_out[]{14, 44};    // a Monday and a Wednesday, in days behind it
constexpr int month_starts[]{0, 31, 59, 90};
constexpr int data_ends[]{67, 46};   // with a Friday in March or in February. The last eight days aren't compared
constexpr int short_close = 720;     // the holiday's session, in minutes from midnight
constexpr Stamp at(int day, int minutes) { return ((first + day) * 1440 + 300 + minutes) * 60'000; }
bool listed(int day) {
    return day % 7 < 5 && std::find(std::begin(left_out), std::end(left_out), day) == std::end(left_out);
}
int month_of(int day) {
    int month = 0;
    while (day >= month_starts[month + 1]) ++month;
    return month;
}

struct Market {
    const char* hours;
    int opens, closes;  // in minutes from midnight of the date, five hours behind UTC
};
constexpr Market markets[]{{"1700-1700", -420, 1020}, {"1700-1600", -420, 960}, {"0900-1500", 540, 900}};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) price = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

constexpr const char* asked[]{"W", "M"};
struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 4>> looks;  // by row: the week and the month in the text, then made while it runs

    explicit Script(const Market& market) {
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    double made(std::size_t place) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({2 + place, asked[place], service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked[place], false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < 2; ++id) register_security_eval(id, asked[id], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(0), made(1)}); }

    std::array<double, 2> known_{};
};

bool ends_with_its_listed_days(const Market& market, int data_end, bool weeks_on_file, bool months_on_file,
                               bool days_on_file = false) {
    std::vector<Bar> rows, days, files[2];
    bool goes_on = false;  // whether the exchange's day began with the holiday's session
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<std::array<double, 2>> right;  // by row
    std::array<double, 2> over{};              // the closes of the last week and month that have ended
    const bool on_file[]{weeks_on_file, months_on_file};
    int held[]{-1, -1};
    for (int day = 0; day <= data_end; ++day) {
        if (day % 7 > 4) continue;
        const int closes = listed(day) ? market.closes : short_close;
        const auto begins = static_cast<double>(rows.size() + 1);
        for (int minutes = market.opens; minutes < closes; minutes += 60) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at(day, minutes)});
        }
        const auto ends = static_cast<double>(rows.size());
        if (!std::exchange(goes_on, !listed(day)))
            days.push_back({begins, begins, begins, begins, 1, at(day, market.opens)});
        days.back().high = days.back().close = ends;
        const int period[]{day / 7, month_of(day)};
        for (std::size_t of = 0; of < 2; ++of) {
            const int stamped = of ? month_starts[period[of]] : day - day % 7;
            if (std::exchange(held[of], period[of]) != period[of])
                files[of].push_back({begins, begins, begins, begins, 1, at(stamped, 60)});
            files[of].back().high = ends + 1;
            files[of].back().close = ends + 0.5;
        }
        // The week and the month end with the last row of their last day on the list.
        int next = day + 1;
        while (!listed(next)) ++next;
        const bool compared = day < data_end - 8;
        if (compared) right.resize(rows.size(), over);
        if (!listed(day)) continue;
        list.emplace_back(at(day, market.opens), at(day, market.closes));
        if (next / 7 != period[0]) over[0] = ends + (weeks_on_file ? 0.5 : 0);
        if (month_of(next) != period[1]) over[1] = ends + (months_on_file ? 0.5 : 0);
        if (compared) right.back() = over;
    }

    const auto name = std::string("[") + market.hours + (weeks_on_file ? ", weeks on file" : "")
        + (months_on_file ? ", months on file" : "") + (days_on_file ? ", days on file" : "")
        + (data_end < month_starts[2] ? ", no March" : "") + "] ";
    Script script(market);
    bool ready = script.set_symbol_calendar(list);
    if (days_on_file)
        ready = ready && script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    for (std::size_t of = 0; of < 2; ++of)
        if (on_file[of]) ready = ready && script.set_native_security_feed(
            asked[of], files[of].data(), static_cast<int>(files[of].size()));
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!ready || !script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " rows without an error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < 4; ++way) {
        std::size_t wrong = 0, where = 0;
        for (std::size_t row = 0; row < right.size(); ++row)
            if (script.looks[row][way] != right[row][way % 2] && !wrong++) where = row;
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << '"' << asked[way % 2] << '"'
                  << (way < 2 ? " in the script's text" : " made while it runs") << ": wrong on " << wrong << " of "
                  << right.size() << " rows, first on row " << where + 1 << ": expected " << right[where][way % 2]
                  << ", got " << script.looks[where][way] << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool weeks : {false, true})
            for (const bool months : {false, true})
                // On hours within a date 01:00 isn't behind the opening, and a file says nothing new.
                if (market.opens < 0 || !(weeks || months))
                    for (const int end : data_ends) ok &= ends_with_its_listed_days(market, end, weeks, months);
    for (const Market& market : markets)
        for (const int end : data_ends)
            if (market.opens < 0) ok &= ends_with_its_listed_days(market, end, true, true, true);
    return ok ? 0 : 1;
}
