#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's own weeks and months can be stamped where each of them ends, beside a chart whose bars have the
// stamps of their openings or of midnight. A file of last closes has the same stamps. The run's own bars tell the two
// apart by their prices: by the closes and the openings, and where an exchange has some of its own, as from an auction,
// by the highs and the lows: "what trades between two stamps of such a file lies inside the bar that ends with the
// second one" (docs/pages/mtf.md). So a request for a week or a month shows what it shows beside the same file at its
// openings, on a chart of days, of weeks, of months and of days that the run joins from hours, whether the script's
// text names the request or the script makes it while it runs. Where all prices are alike nothing tells it, and the run
// says so once.
//
// So it is beside a file of last closes. There a week that begins ahead of the end of a month isn't over with it, also
// where a weekend lies between its stamp and its first day. A share opens behind its midnight, and with lookahead a
// chart of such stamps "shows the last bar that isn't stamped behind the chart bar's own opening" (the same page). That
// is the week before beside openings, and the very week beside last closes, as on a chart that has openings, too.
//
// The first bar of such a file has its stamp ahead of the chart's data and all of its trading in them. It belongs to
// them on a chart of weeks or months: whole weeks can't make a month, for the last of them goes on into the next one. A
// month can also be made of the exchange's days. It ends with its own last day beside days at the last closes, too. So
// it does where the run has the list of all trading days: a stamp at the close of a listed day stands for the next day
// on the list, also behind a weekend. March begins with a Monday here.
//
// Where a market closes for an hour, the chart's bars can also have the stamp of the close in front of them, an hour
// ahead of their openings. Each of them lasts up to the next stamp all the same, and so their prices tell it, too.
// The day of 31 March, a Monday, has its stamp on the Sunday then, 24 hours ahead of the close of its month.
//
// The dates and the prices are made up: the days count from 1 on, and each trades around its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
// The file begins with January. The chart begins with the first weekday of February or March, a Monday, and ends with
// May's last one. February ends with a week, and March inside of one.
constexpr Stamp file_begins = on(1, 6), last_date = on(5, 30);
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return static_cast<int>(native_calendar::native_civil_date(date).month); }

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
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, -540, 825, true}};

enum class Stamped { opening, midnight, midnight_utc, own_close, last_close, close_before };
constexpr const char* stamp_names[]{"their openings", "midnight", "midnight in UTC", "their own closes",
                                    "the last closes before them", "the closes in front of them"};
enum class Prices { of_the_chart, of_an_auction, all_alike };
constexpr const char* price_names[]{"", ", with openings and closes of their own", ", all prices alike"};

struct Chart {
    const char *rows, *timeframe, *asked, *file;
    Stamp begins = on(2, 3);
    bool listed = false;  // whether the run has the list of all trading days
};
constexpr Chart charts[]{{"1D", "1D", "1W", "1W"}, {"1D", "1D", "1M", "1M"}, {"1W", "1W", "1M", "1M"},
                         {"1M", "1M", "1W", "1W"}, {"60", "1D", "1W", "1W"}, {"60", "1D", "1M", "1M"},
                         {"1W", "1W", "1M", "1M", on(3, 3)}, {"1W", "1W", "1M", "1D", on(3, 3)},
                         {"1W", "1W", "1M", "1D", on(3, 3), true}};

// Which day, week or month holds a date.
Stamp period(const std::string& timeframe, Stamp date) {
    return timeframe == "1M" ? month_of(date) : timeframe == "1W" ? (date - file_begins) / 7 : date;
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

struct Result {
    std::vector<Looks> looks;
    std::string error;
    bool warns = false;
};

Result run(const Market& market, const Chart& chart, Stamped rows_stamped, Stamped file_stamped, Prices prices) {
    std::vector<Bar> rows, file;
    double number = 0;
    Stamp before = file_begins - 3;  // the last date that traded, at first a Friday
    const std::string rows_tf = chart.rows, asked = chart.asked;
    for (Stamp date = file_begins; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        ++number;
        const double price = prices == Prices::all_alike ? 100 : number, low = price - 0.5, high = price + 0.5;
        const auto stamp = [&](Stamped how) {
            if (how == Stamped::opening) return market.opening(date);
            if (how == Stamped::midnight) return market.at(date, 0);
            if (how == Stamped::midnight_utc) return date * 86'400'000;
            if (how == Stamped::close_before) return market.opening(date) - 3'600'000;
            return market.at(how == Stamped::own_close ? date : before, market.closes);
        };
        const auto join = [&](std::vector<Bar>& bars, const std::string& timeframe, Stamped how, double open,
                              double close) {
            if (bars.empty() || period(timeframe, before) != period(timeframe, date))
                bars.push_back({open, high, low, close, 0, stamp(how)});
            Bar& bar = bars.back();
            bar.high = std::max(bar.high, high);
            bar.low = std::min(bar.low, low);
            bar.close = close;
            bar.volume += 1;
            if (how == Stamped::own_close) bar.timestamp = stamp(how);
        };
        const double apart = prices == Prices::of_an_auction ? 0.25 : 0;
        join(file, chart.file, file_stamped, price + apart, price + apart);
        if (date >= chart.begins && rows_tf != "60") {
            join(rows, rows_tf, rows_stamped, price, price);
        } else if (date >= chart.begins) {
            // The hours of the date itself. The first one opens the day, and the last one closes it, a short one, too.
            const int first = market.friday ? 525 : std::max(market.opens, 0);
            for (int minutes = first; minutes < market.closes; minutes += 60)
                rows.push_back({price, high, low, price, 1, market.at(date, minutes)});
        }
        before = date;
    }
    std::vector<std::pair<Stamp, Stamp>> days;  // the list goes on for a month behind the chart
    for (Stamp date = file_begins; chart.listed && date <= on(6, 30); ++date)
        if (weekday(date) < 5) days.emplace_back(market.opening(date), market.at(date, market.closes));
    Script script(market, asked);
    if ((!chart.listed || script.set_symbol_calendar(days))
        && script.set_native_security_feed(chart.file, file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), rows_tf, chart.timeframe);
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    return {script.looks, script.last_error(),
            said.find("\"exchange_bars_stamped_at_a_close\"") != std::string::npos};
}

std::string name_of(const Market& market, const Chart& chart, Stamped rows, Stamped file, Prices prices) {
    return std::string("[") + market.hours + ", a chart of \"" + chart.timeframe + "\" from \"" + chart.rows + "\" at "
        + stamp_names[static_cast<int>(rows)] + " in month " + std::to_string(month_of(chart.begins)) + ", \""
        + chart.asked + "\" beside \"" + chart.file + "\" on file at " + stamp_names[static_cast<int>(file)]
        + price_names[static_cast<int>(prices)] + (chart.listed ? ", all trading days listed] " : "] ");
}

// The last date of the week or the month with which the chart begins, by its number.
double first_close(const Chart& chart) {
    double number = 0;
    for (Stamp date = file_begins; period(chart.asked, date) <= period(chart.asked, chart.begins); ++date)
        if (weekday(date) < 5) ++number;
    return number;
}

bool as_at_openings(const Market& market, const Chart& chart, Stamped rows, Stamped file, Prices prices) {
    const auto name = name_of(market, chart, rows, file, prices);
    const bool last = file == Stamped::last_close, of_days = std::string(chart.rows) == "1D";
    const double apart = prices == Prices::of_an_auction ? 0.25 : 0;
    // A file of last closes stamps the first of these bars ahead of the chart's data. A chart of days makes it of its
    // own rows, whole and with the chart's prices. So it isn't asked there.
    const double left_out = last && of_days && apart > 0 ? first_close(chart) + apart : -1;
    const auto want = run(market, chart, last ? Stamped::opening : rows, Stamped::opening, prices);
    const auto got = run(market, chart, rows, file, prices);
    if (!want.error.empty() || !got.error.empty() || want.looks.empty() || got.looks.size() != want.looks.size()) {
        std::cerr << "NOT COMPARED " << name << got.looks.size() << " chart bars and " << want.looks.size() << ", '"
                  << got.error << "' and '" << want.error << "'\n";
        return false;
    }
    bool ok = !got.warns;
    if (got.warns) std::cerr << "FAIL " << name << "expected no warning of the file's stamps\n";
    for (std::size_t way = 0; way < Looks{}.size(); ++way) {
        std::size_t wrong = 0, first = 0;
        for (std::size_t bar = 0; bar < got.looks.size(); ++bar) {
            if (got.looks[bar][way] == want.looks[bar][way] || want.looks[bar][way] == left_out || wrong++) continue;
            first = bar;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << (way % 2 ? "with lookahead" : "without it")
                  << (way < 2 ? "" : ", made while it runs") << ": " << wrong << " of " << got.looks.size()
                  << " chart bars, first " << first + 1 << ": expected " << want.looks[first][way]
                  << " as beside a file at its openings, got " << got.looks[first][way] << '\n';
    }
    return ok;
}

// Without lookahead the last week or month that is over with the chart bar, and with it the one that holds the chart
// bar's first day: a longer request beside a file at its openings, by the dates.
bool openings_show(const Market& market, const Chart& chart, Stamped rows) {
    const auto name = name_of(market, chart, rows, Stamped::opening, Prices::of_an_auction);
    const auto got = run(market, chart, rows, Stamped::opening, Prices::of_an_auction);
    std::vector<std::pair<Stamp, Stamp>> bars;  // the dates of each chart bar
    double number = 0;
    std::vector<std::pair<Stamp, double>> days;  // the dates that trade, with their closes on file
    for (Stamp date = file_begins; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        days.emplace_back(date, ++number + 0.25);
        if (date < chart.begins) continue;
        if (bars.empty() || period(chart.timeframe, bars.back().first) != period(chart.timeframe, date))
            bars.emplace_back(date, date);
        bars.back().second = date;
    }
    if (!got.error.empty() || got.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << got.looks.size() << " chart bars, '" << got.error << "'\n";
        return false;
    }
    const auto close_of = [&](Stamp held) {
        double close = 0;
        for (const auto& day : days)
            if (period(chart.asked, day.first) == held) close = day.second;
        return close;
    };
    bool ok = true;
    for (std::size_t bar = 0; bar < bars.size(); ++bar) {
        const auto next = bars[bar].second + (weekday(bars[bar].second) == 4 ? 3 : 1);
        const auto over = period(chart.asked, next) - 1, begun = period(chart.asked, bars[bar].first);
        for (std::size_t way = 0; way < Looks{}.size(); ++way) {
            // What was over ahead of the data isn't asked here.
            if (way % 2 == 0 && over < period(chart.asked, chart.begins)) continue;
            const double right = close_of(way % 2 ? begun : over);
            if (got.looks[bar][way] == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << (way % 2 ? "with lookahead" : "without it")
                      << (way < 2 ? "" : ", made while it runs") << ", chart bar " << bar + 1 << ": expected " << right
                      << ", got " << got.looks[bar][way] << '\n';
        }
    }
    return ok;
}

bool says_so(const Market& market, const Chart& chart, Stamped file) {
    const auto got = run(market, chart, Stamped::opening, file, Prices::all_alike);
    const bool right = file != Stamped::opening;
    if (got.error.empty() && got.warns == right) return true;
    std::cerr << "FAIL " << name_of(market, chart, Stamped::opening, file, Prices::all_alike) << "expected "
              << (right ? "a" : "no") << " warning of the file's stamps, got '" << got.error << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts) {
            const bool hours = std::string(chart.rows) == "60", shorter = std::string(chart.timeframe) == "1M";
            const bool days = std::string(chart.file) == "1D";  // only the opening prices tell how they are stamped
            for (const Stamped rows :
                 {Stamped::opening, Stamped::midnight, Stamped::midnight_utc, Stamped::close_before}) {
                if (hours && rows != Stamped::opening) continue;
                // Of these markets one opens an hour behind its close.
                if (rows == Stamped::close_before && market.closes - market.opens != 1380) continue;
                if (chart.listed) {
                    // The list dates a stamp at a close, so days at the last closes are asked, beside whole weeks.
                    if (rows != Stamped::close_before)
                        ok &= as_at_openings(market, chart, rows, Stamped::last_close, Prices::of_the_chart);
                    continue;
                }
                if (!shorter) ok &= openings_show(market, chart, rows);
                for (const Stamped file : {Stamped::own_close, Stamped::last_close})
                    for (const Prices prices : {Prices::of_the_chart, Prices::of_an_auction})
                        if ((!hours && !days) || prices == Prices::of_the_chart)
                            ok &= as_at_openings(market, chart, rows, file, prices);
            }
            if (days) continue;
            for (const Stamped file : {Stamped::opening, Stamped::own_close, Stamped::last_close})
                ok &= says_so(market, chart, file);
        }
    return ok ? 0 : 1;
}
