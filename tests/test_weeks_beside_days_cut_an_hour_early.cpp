#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can cut its days at one time by UTC that lies an hour ahead of the market's close in winter and at the close
// in summer. The run has these days for its chart, or joins pairs or weeks of them. The exchange's own weeks and months
// stand beside them, cut at the same time, and each has the stamp of its first date. So it opens with the day that has
// this stamp, whatever the hours say of such a time: "With lookahead off, a chart bar sees the last period that has
// ended by the chart bar's end. With lookahead on, it sees the period that holds the chart bar's start"
// (docs/pages/mtf.md). In front of it in such a request stands the one before it on file, and in front of the first
// one there is none: that one isn't shown twice. April and July begin with a Sunday here, and their stamps lie on the
// Saturday, on which the file has no day. They open with the next one, and the others keep theirs all the same. A file
// can also have months of whole sessions with these stamps. Such a month begins inside the day of its stamp in winter,
// and the prices show it: this day still has the last hour of the month before. A request that is made while the script
// runs shows what a written one does. In the chart's own timeframe "each chart bar reads itself, with lookahead on or
// off", and bars that are "installed for this timeframe [...] go first" (the same page). So a chart of weeks shows the
// week on file that has its dates, and a chart of months the month. The run counts a day that is stamped ahead of the
// evening for the week or the month before, though the next one on file begins with it. That one has later prices, and
// the chart bar doesn't show it.
// The cut can also lie an hour behind the opening, in summer beside hours without a pause. Then a week of whole
// sessions opens ahead of the stamp of its first date, with a Sunday's short day. The prices show this as well: that
// day has the first one of the week, and the day in front of it the last one of the week before. The list of all
// trading days says the same.
// Another file has whole sessions for its days, each stamped at midnight UTC, while a week and a month have the stamp
// of their opening. In winter that one lies inside the row of their first day, an hour behind its stamp. They open with
// this day, also if the next one opens at the same price, as each Tuesday of the winter does here.
// The dates and the prices are made up: an hour opens at its number and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// From a Monday to a Friday. The clocks go forward on a Sunday.
constexpr Stamp first_date = in_2029(1, 1), last_date = in_2029(7, 13), forward = in_2029(3, 11);

struct Market {
    const char *zone, *hours;
    int opens, closes;  // on the evening before the date of the session, and on that date
    int behind_utc;     // in winter
    int cut;            // when each day of the file begins, in hours of UTC
    bool listed;        // with the list of all trading days
    bool openings;      // whether the weeks and the months are stamped where they open
};
constexpr Market markets[]{{"America/Chicago", "1700-1600:23456", 17, 16, 6, 21, false, false},
                           {"America/New_York", "1800-1700", 18, 17, 5, 21, false, false},
                           {"America/New_York", "1700-1700", 17, 17, 5, 22, false, false},
                           {"America/New_York", "1700-1700", 17, 17, 5, 22, true, false},
                           {"America/Chicago", "1900-0745,0830-1320", 19, 13, 6, 24, false, true}};
constexpr Market without_pause{"America/New_York", "1700-1700", 17, 17, 5, 21, false, false};

struct Data {
    std::vector<Bar> days, weeks, months;
    std::vector<std::pair<Stamp, Stamp>> list;
};
// `whole`: the weeks and the months have the whole sessions of their dates. Else they are cut with the days.
Data data_of(const Market& market, bool whole) {
    Data out;
    Stamp day = 0, week = 0, month = 0;
    int number = 0;
    const auto cut_of = [&](Stamp first) { return ((first - 1) * 24 + market.cut) * hour; };
    const auto add = [&](std::vector<Bar>& bars, Stamp& before, Stamp first, Stamp stamp) {
        const double opens = number, closes = number + 0.5;
        if (bars.empty() || first != before) bars.push_back({opens, closes, opens, closes, 0, stamp});
        before = first;
        bars.back().high = bars.back().close = closes;
        bars.back().volume += 1;
    };
    for (Stamp date = first_date; date <= last_date; ++date) {
        if ((date - first_date) % 7 > 4) continue;
        for (int at = market.opens - 24; at < market.closes; ++at) {
            const auto by_clock = at < 0 ? date - 1 : date;
            const Stamp utc = date * 24 + at + market.behind_utc - (by_clock < forward ? 0 : 1);
            // The day that the file begins at the cut of one date holds most of the next one, and is named by that.
            const Stamp its = (utc - market.cut) / 24 + 1, counts = whole ? date : its;
            const auto civil = native_calendar::native_civil_date(counts);
            const Stamp monday = counts - (counts - first_date) % 7;
            const Stamp first = native_calendar::native_civil_days(civil.year, civil.month, 1);
            ++number;
            add(out.days, day, its, cut_of(its));
            add(out.weeks, week, monday, market.openings ? utc * hour : cut_of(monday));
            add(out.months, month, first, market.openings ? utc * hour : cut_of(first));
            if (at == market.opens - 24) out.list.emplace_back(utc * hour, 0);
            out.list.back().second = (utc + 1) * hour;
        }
    }
    for (std::size_t tuesday = 1; market.openings && out.days[tuesday].timestamp < forward * 24 * hour; tuesday += 5)
        out.days[tuesday].open = out.days[tuesday].low = out.days[tuesday - 1].open;
    return out;
}

struct Request {
    const char* timeframe;
    bool ahead;  // with lookahead
};
// The opening and the close of the bar that a request shows, and those of the one before it.
struct Read {
    double opens = 0, closes = 0, opened = 0, closed = 0;
    bool operator==(const Read& other) const {
        return opens == other.opens && closes == other.closes && opened == other.opened && closed == other.closed;
    }
};
std::string text(const Read& read) {
    const auto bar = [](double opens, double closes) {
        return opens == 0 ? std::string("nothing") : std::to_string(opens) + " to " + std::to_string(closes);
    };
    return bar(read.opens, read.closes) + " behind " + bar(read.opened, read.closed);
}
struct Shown {
    Read read;
    bool over = false;
    // Without lookahead a bar shows when it is over. With it the newest one can still go on.
    void take(const Bar& bar, bool complete, bool ahead) {
        if (!complete && !ahead) return;
        const bool next = std::exchange(over, complete);
        read = {bar.open, bar.close, next ? read.opens : read.opened, next ? read.closes : read.closed};
    }
};

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Read>> reads;          // of each chart bar
    std::vector<std::pair<double, double>> chart;  // the opening and the close of each

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown shown;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) { shown.take(bar, complete, cursor.lookahead_on); },
                        [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Market& market, const std::vector<Request>& requests, bool made)
        : asked(requests), during(made), shown_(requests.size()) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    std::vector<Shown> shown_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        shown_[place].take(bar, complete, asked[place].ahead);
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < asked.size(); ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown_[i] = dynamic_cast<const Made&>(service.published(handle)).shown;
        }
        chart.emplace_back(bar.open, bar.close);
        reads.emplace_back();
        for (const Shown& shown : shown_) reads.back().push_back(shown.read);
    }
};

bool check(const Market& market, bool whole, const std::string& timeframe, bool during,
           const std::vector<Request>& asked) {
    const auto data = data_of(market, whole);
    const auto name = std::string(market.hours) + ", cut at " + std::to_string(market.cut)
        + (market.listed ? " with the list" : "") + ", a chart of " + timeframe
        + (whole ? ", weeks and months of whole sessions" : "") + (market.openings ? " at their openings" : "")
        + (during ? ", made while the script runs" : "");
    Script script(market, asked, during);
    const auto beside = [&](const char* requested, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(requested, bars.data(), static_cast<int>(bars.size()));
    };
    if (beside("W", data.weeks) && beside("M", data.months)
        && (!market.listed || script.set_symbol_calendar(data.list)))
        script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", timeframe);
    if (!script.last_error().empty() || script.chart.size() < (timeframe == "1M" ? 7u : 25u)) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.chart.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t place = 0; place < asked.size(); ++place) {
        const Request& request = asked[place];
        const auto& file = request.timeframe[0] == 'W' ? data.weeks : data.months;
        const bool itself = timeframe == std::string("1") + request.timeframe;
        // The last bar on file that is over by the end of a chart bar. By its date the Sunday with which the data begin
        // ends a week that the file doesn't have.
        const auto own = [&](std::size_t at) {
            auto its = script.chart[at];
            for (const Bar& bar : file)
                if (bar.close <= script.chart[at].second) its = {bar.open, bar.close};
            return its;
        };
        std::size_t wrong = 0;
        // Nothing tells whether the bars with which the data end go on.
        for (std::size_t at = 0; at + 1 < script.chart.size(); ++at) {
            const auto& [opens, closes] = script.chart[at];
            Read want;
            for (std::size_t i = 0; itself && i <= at; ++i)
                want = {own(i).first, own(i).second, want.opens, want.closes};
            for (const Bar& bar : file)
                if (!itself && (request.ahead ? bar.open <= opens : bar.close <= closes))
                    want = {bar.open, bar.close, want.opens, want.closes};
            const Read& got = script.reads[at][place];
            if (got == want || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << request.timeframe << '"'
                      << (request.ahead ? " with lookahead" : "") << " on the chart bar from " << opens << " to "
                      << closes << ": expected " << text(want) << ", got " << text(got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.chart.size() - 1 << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    const std::vector<Request> weeks{{"W", false}, {"W", true}}, months{{"M", false}, {"M", true}};
    std::vector<Request> both = weeks;
    both.insert(both.end(), months.begin(), months.end());
    bool ok = true;
    for (const Market& market : markets)
        for (const bool whole : {false, true}) {
            // A list that ends the days elsewhere than the file is another matter, and whole days cut no session.
            if ((market.listed || market.openings) && !whole) continue;
            for (const char* const timeframe : {"1D", "2D", "1W"})
                for (const bool during : {false, true})
                    ok &= check(market, whole, timeframe, during, timeframe[1] == 'W' ? months : both);
        }
    // The chart's own weeks and months, where the data begin ahead of a Sunday's evening.
    for (const Market& market : {markets[0], markets[1], without_pause})
        for (const bool whole : {false, true}) {
            for (const bool during : {false, true}) ok &= check(market, whole, "1W", during, weeks);
            ok &= check(market, whole, "1M", true, {{"M", true}});
        }
    return ok ? 0 : 1;
}
