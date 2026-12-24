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

// A chart of weeks or months can be stamped where each of its bars ends, and the exchange's days, weeks or months
// beside it at the last close in front of each. Such a file has the stamps of one whose own bars end there: both stand
// on Fridays at the close. "Where the prices of the run's own bars show it, the bar is that of the day, the week or the
// month that ends there" (docs/pages/mtf.md). Here they show the other kind: a chart bar opens at the price of the bar
// on file that is stamped at the last close in front of it. So every request shows the dates that it has beside a file
// at its openings: without lookahead the last bar that is over with the chart bar, and with it the one that holds the
// chart bar's first day. A bar that begins behind the chart bar would show a price from the future.
//
// So it is whether the script's text names the request or the script makes it while it runs, without a word about the
// trading days and with a list of all of them that begins with the data, and where the data begin inside a month. With
// such a list the last close in front of a month lies between two trading days, also beside a chart that is stamped at
// its openings: it stands for the later one. A file of own closes beside a chart of own closes is read as one.
//
// The bar with which the data begin can be missing, for its stamp lies ahead of them. Then the request shows nothing.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// Most files begin with a Monday ahead of every chart, from which two weeks are counted, too, and end with May's last
// weekday, a Friday.
constexpr Stamp file_begins = on(1, 6), last_date = on(5, 30);

struct Market {
    const char *hours, *zone;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date; an evening opens ahead of it
    bool friday;        // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(friday && weekday(date) == 0 ? date - 2 : date, opens); }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", 300, 570, 960, false},
                           {"1800-1700", "Etc/GMT+5", 300, -360, 1020, false},
                           {"1700-1700", "Etc/GMT+5", 300, -420, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, -540, 825, true}};

struct Chart {
    const char *timeframe, *asked;
    Stamp first;  // the Monday with which its data begin
    Stamp filed = file_begins, last = last_date;  // the first day on file, and the last one of both
    Stamp off = 0;                                // a weekday on which nothing trades, which only the list tells
};
constexpr Chart charts[]{{"1W", "1D", on(2, 3)}, {"1W", "1W", on(2, 3)},  {"1W", "2W", on(2, 3)},
                         {"1W", "1M", on(2, 3)}, {"1W", "1M", on(2, 24)}, {"1M", "1D", on(2, 3)},
                         {"1M", "1W", on(2, 3)}, {"1M", "1M", on(2, 3)},  {"1M", "3M", on(2, 3)}};
// A week of four days, since February's last Friday is off, and the first day of the next week. Each of the two stamps
// lies ahead of a weekday of its own week, as in a file that stamps its weeks at the closes of their first days.
constexpr Chart two_weeks{"1W", "1M", on(2, 24), on(2, 24), on(3, 3), on(2, 28)};

enum class Stamped { opening, own_close, last_close };
constexpr const char* stamp_names[]{"its openings", "its own closes", "the last closes in front"};

// Tells the bars of a timeframe apart.
Stamp bar_of(const std::string& timeframe, Stamp date) {
    const int count = timeframe[0] - '0';
    if (timeframe[1] == 'D') return date;
    if (timeframe[1] == 'W') return (date - file_begins) / (7 * count);
    return (native_calendar::native_civil_date(date).month - 1) / count;
}

using Looks = std::array<double, 4>;  // without lookahead and with it, in the text and then made while the script runs

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar

    Script(const Market& market, std::string timeframe) : asked_(std::move(timeframe)) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double price = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) price = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    double made(bool ahead) {
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 1;
        const auto handle = service.get_or_create({place, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int id : {0, 1}) register_security_eval(id, asked_, input_tf_, id == 1, false);
    }
    // A generated script keeps a second value of a request, and asks which one to read.
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || id == 1) current_[place] = bar.close;
        if (current_request_delivery(id).eligible) selected_[place] = current_[place];
    }
    void on_source_bar(const Bar&) override {
        Looks look{};
        for (const int id : {0, 1}) {
            const auto place = static_cast<std::size_t>(id);
            const bool selected = current_request_read(id).action == source::PineRequestReadAction::Selected;
            look[place] = selected ? selected_[place] : current_[place];
            look[place + 2] = made(id == 1);
        }
        looks.push_back(look);
    }

    const std::string asked_;
    std::array<double, 2> current_{}, selected_{};
};

bool check(const Market& market, const Chart& chart, bool listed, Stamped rows_stamped, Stamped file_stamped) {
    const std::string timeframe = chart.timeframe, asked = chart.asked;
    std::vector<Stamp> dates;
    const auto trades = [&](Stamp date) { return weekday(date) < 5 && date != chart.off; };
    for (Stamp date = chart.filed; date <= chart.last; ++date)
        if (trades(date)) dates.push_back(date);
    std::vector<Bar> rows, file;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<std::pair<std::size_t, std::size_t>> days;  // the first and the last one of each chart bar
    Stamp before = market.at(chart.filed - 3, market.closes);  // the last close, at first a Friday's
    for (std::size_t day = 0; day < dates.size(); ++day) {
        const Stamp date = dates[day], opens = market.opening(date), closes = market.at(date, market.closes);
        const double number = static_cast<double>(day + 1);
        const auto join = [&](std::vector<Bar>& bars, const std::string& length, Stamped how) {
            const bool begins = bars.empty() || bar_of(length, dates[day - 1]) != bar_of(length, date);
            if (begins)
                bars.push_back({number, number, number, number, 0, how == Stamped::last_close ? before : opens});
            Bar& bar = bars.back();
            bar.high = bar.close = number;
            bar.volume += 1;
            if (how == Stamped::own_close) bar.timestamp = closes;
            return begins;
        };
        join(file, asked, file_stamped);
        if (date >= chart.first) {
            if (join(rows, timeframe, rows_stamped)) days.emplace_back(day, day);
            days.back().second = day;
            list.emplace_back(opens, closes);
        }
        before = closes;
    }
    const auto name = std::string("[") + market.hours + ", a chart of \"" + timeframe + "\" at "
        + stamp_names[static_cast<int>(rows_stamped)] + ", \"" + asked + "\" on file at "
        + stamp_names[static_cast<int>(file_stamped)] + ", the data from day " + std::to_string(days.front().first + 1)
        + " on" + (listed ? ", all trading days told" : "") + "] ";
    Script script(market, asked);
    if ((!listed || script.set_symbol_calendar(list))
        && script.set_native_security_feed(asked, file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), timeframe, timeframe);
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto close_of = [&](Stamp held) {
        double close = 0;
        for (std::size_t day = 0; day < dates.size(); ++day)
            if (bar_of(asked, dates[day]) == held) close = static_cast<double>(day + 1);
        return close;
    };
    bool ok = true;
    for (std::size_t way = 0; way < Looks{}.size(); ++way) {
        const bool ahead = way % 2 == 1;
        for (std::size_t bar = 0; bar < days.size(); ++bar) {
            // The first day, or the last one of a requested bar that doesn't go on behind the chart bar.
            auto day = ahead ? days[bar].first : days[bar].second;
            Stamp next = dates[days[bar].second] + 1;
            while (!trades(next)) ++next;
            while (!ahead && day > 0 && bar_of(asked, dates[day]) == bar_of(asked, next)) --day;
            if (dates[day] < chart.first) continue;  // what was over ahead of the data isn't asked here
            const Stamp held = bar_of(asked, dates[day]);
            const double right = close_of(held), shown = script.looks[bar][way];
            const bool can_be_missing = held == bar_of(asked, chart.first);
            if (shown == right || (can_be_missing && shown == 0)) continue;
            ok = false;
            std::cerr << "FAIL " << name << (ahead ? "with lookahead" : "without it")
                      << (way < 2 ? "" : ", made while it runs") << ", first on chart bar " << bar + 1 << " of "
                      << days.size() << ", the days " << days[bar].first + 1 << " to " << days[bar].second + 1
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
        for (const Chart& chart : charts)
            for (const bool listed : {false, true}) {
                ok &= check(market, chart, listed, Stamped::own_close, Stamped::last_close);
                ok &= check(market, chart, listed, Stamped::opening, Stamped::last_close);
                // Of several weeks or months only the last closes in front are asked.
                if (chart.asked[0] == '1') ok &= check(market, chart, listed, Stamped::own_close, Stamped::own_close);
            }
    for (const Market& market : markets)
        for (const Stamped file_stamped : {Stamped::last_close, Stamped::own_close})
            ok &= check(market, two_weeks, true, Stamped::own_close, file_stamped);
    return ok ? 0 : 1;
}
