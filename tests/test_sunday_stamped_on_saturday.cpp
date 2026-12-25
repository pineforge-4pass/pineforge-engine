#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The hours are 1700-1700, five hours behind UTC, and the exchange's daily file is cut and stamped at the midnight of a
// place an hour ahead of UTC. That is 18:00 here. So a bar stamped on Wednesday at 18:00 is Thursday's: "its date is
// still that of the hours that hold its stamp" (docs/pages/mtf.md). A market that opens on Sunday evening "has a short
// day for that Sunday: the first hours of Monday's session. In a week or a month it counts with that session" (the same
// page). Such a file stamps this day on Saturday at 18:00. A file that stamps its bars "on the evening before, inside
// that evening's own hours" has bars on Sundays and none on Fridays, and there every stamp stands for the next day (the
// same page). This one has more bars on Saturdays than on Thursdays, one for each Friday, as soon as it ends inside a
// week. But here the evening is the next date's own, and no bar moves. A request for "W" or "M" shows the days of
// these dates, beside a list of all trading days and without one, and "D" each day of the file by itself where no list
// says which dates trade. The request is written in the script or made while it runs. Main counts such a day for the
// date of its last row: January closes there with row 1009 for 1033, a day early, also beside the list. The data begin
// inside December, so that month stays empty, and beside the list the first week does, too, on main as well. Only what
// comes behind the first week and the first month is compared. The dates and the prices are made up: the k-th row
// trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
// From a Monday to a Wednesday: eleven Sundays, ten Fridays. January begins on a Monday, February on a Thursday.
constexpr Stamp first = native_calendar::native_civil_days(2028, 12, 4);
constexpr Stamp last = native_calendar::native_civil_days(2029, 2, 14);
constexpr Stamp at(Stamp date, int hours) { return (date * 24 + hours + 5) * hour; }
constexpr bool trades(Stamp date) { return date >= first && (date - first) % 7 < 5; }

struct Data {
    std::vector<Bar> rows, days;
    std::vector<Stamp> dates;  // for which each row counts in a week and a month: the date of its day on file
    std::vector<Stamp> filed;  // the stamp of the day on file that holds each row
    SessionDates::Values list;
};
Data data() {
    Data out;
    for (Stamp date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        out.list.emplace_back(at(date, -7), at(date, 17));
        for (int hours = -7; hours < 17; ++hours) {
            const auto k = static_cast<double>(out.rows.size() + 1);
            const Bar row{k, k, k, k, 1, at(date, hours)};
            // The first hour is the last one of the day before on file. Behind a weekend that is a Sunday's.
            const bool behind = hours == -7;
            const Stamp stamp = at(behind ? date - 1 : date, -6);
            if (out.days.empty() || out.days.back().timestamp != stamp) {
                out.days.push_back(row);
                out.days.back().timestamp = stamp;
            } else {
                out.days.back().high = out.days.back().close = k;
                out.days.back().volume += 1;
            }
            out.rows.push_back(row);
            out.dates.push_back(behind && trades(date - 1) ? date - 1 : date);
            out.filed.push_back(stamp);
        }
    }
    return out;
}

struct Request {
    char unit;
    bool ahead;  // with lookahead
};

struct Script final : source::PineStrategyHost {
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        int close = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) close = static_cast<int>(bar.close);
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    const std::vector<Request>& asked;
    const bool during;                     // whether the requests are made while the script runs
    std::vector<std::vector<int>> closes;  // of the requested bars, by row

    Script(const std::vector<Request>& requests, bool made) : asked(requests), during(made), now_(requests.size()) {
        set_syminfo_type("forex");
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session("1700-1700");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), std::string(1, asked[i].unit), input_tf_, asked[i].ahead,
                                   false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = static_cast<int>(bar.close);
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < asked.size(); ++i) {
            const std::string timeframe(1, asked[i].unit);
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).close;
        }
        closes.push_back(now_);
    }

    std::vector<int> now_;
};

// The close that a request shows on a row: of the bar that holds it, or else of the last one that is over with it.
int expected(const Data& data, const Request& request, std::size_t row) {
    const auto same = [&](std::size_t one, std::size_t other) {
        if (request.unit == 'D') return data.filed[one] == data.filed[other];
        const auto period = [&](std::size_t at) -> Stamp {
            const auto date = data.dates[at];
            return request.unit == 'W' ? (date - first) / 7 : native_calendar::native_civil_date(date).month;
        };
        return period(one) == period(other);
    };
    std::size_t begins = row, ends = row;
    while (begins > 0 && same(begins - 1, row)) --begins;
    while (ends + 1 < data.rows.size() && same(ends + 1, row)) ++ends;
    return static_cast<int>(request.ahead || ends == row ? ends + 1 : begins);
}

bool check(const Data& data, bool listed, bool during) {
    const auto name = std::string(listed ? "a list of all days" : "no list")
        + (during ? ", made while it runs" : ", written in the script");
    std::vector<Request> asked{{'W', false}, {'W', true}, {'M', false}, {'M', true}};
    if (!listed) asked.insert(asked.end(), {{'D', false}, {'D', true}});
    Script script(asked, during);
    if ((!listed || script.set_symbol_calendar(data.list))
        && script.set_native_security_feed("D", data.days.data(), static_cast<int>(data.days.size())))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", "60");
    if (!script.last_error().empty() || script.closes.size() != data.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << data.rows.size() << " chart bars and no error, got "
                  << script.closes.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        std::size_t wrong = 0;
        // The close of the first week or month. A row that shows it isn't compared.
        const int left_out = asked[i].unit == 'D' ? -1 : expected(data, {asked[i].unit, true}, 0);
        // The data end with the last row, and nothing tells whether its day goes on.
        for (std::size_t row = 0; row + 1 < data.rows.size(); ++row) {
            const int want = expected(data, asked[i], row), got = script.closes[row][i];
            if (want <= left_out || want == got || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].unit << '"' << (asked[i].ahead ? " with lookahead" : "")
                      << " on row " << row + 1 << ": expected " << want << ", got " << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << data.rows.size() - 1 << " rows\n";
    }
    return ok;
}
}  // namespace

int main() {
    const Data all = data();
    bool ok = true;
    for (const bool listed : {false, true})
        for (const bool during : {false, true}) ok = check(all, listed, during) && ok;
    return ok ? 0 : 1;
}
