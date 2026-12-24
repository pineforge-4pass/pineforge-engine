#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's days, weeks and months can be stamped at a midnight, that of the exchange or of a place an hour or
// three behind it. On hours that open at 4:00 each stamp lies ahead of the first trade of its day then. "Beside a chart
// of shorter bars each bar of the exchange counts from the opening of its session, whatever stamp it carries", and on a
// chart that is run from daily bars "it belongs to the same date" (docs/pages/mtf.md). So the first week and the first
// month on file are whole ones, too, although their stamps come before the data: with lookahead each chart bar shows
// the final prices of the week and of the month that hold it, and without lookahead those of the last one that is over.
//
// The dates and the prices are made up: the rows of an hour count from 1 on, and each trades at its number. A day, a
// week or a month opens at the number of its first row and closes at that of its last one.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr const char* zone = "Etc/GMT+5";
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_date = on(2, 3), last_date = on(4, 11);                    // a Monday and a Friday
constexpr Stamp here(Stamp date, int minutes) { return (date * 1440 + minutes + 300) * minute; }

struct Market {
    const char* hours;
    int opens, closes;              // in minutes of the date
    const char* regular = nullptr;  // the regular hours of a symbol with early and late trading
};
constexpr Market markets[]{{"0400-2000:23456", 240, 1200, "0930-1600:23456"},
                           {"0400-2000:23456", 240, 1200},
                           {"0930-1530:23456", 570, 930}};

enum class Chart { hours, joined_days, days };
constexpr const char* chart_names[]{"of hours", "of days joined from hours", "of the file's own days"};
enum class Way { written, plain, made };  // in the script's text, so without lookahead alone, or made while it runs
constexpr const char* way_names[]{"written in the script", "plain", "made while it runs"};

// The numbers of the first and the last row of a bar.
using Held = std::pair<int, int>;

// Which day, week or month holds a date.
Stamp period(char unit, Stamp date) {
    if (unit == 'D') return date;
    return unit == 'W' ? (date + 3) / 7 : native_calendar::native_civil_date(date).month;
}

struct Data {
    std::vector<Bar> rows;
    std::vector<Stamp> dates;  // of each row
    SessionDates list;
};
Data all_data(const Market& market) {
    Data out;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        for (int at = market.opens; at < market.closes; at += 60) {
            const double price = static_cast<double>(out.rows.size() + 1);
            out.rows.push_back({price, price + 0.25, price - 0.25, price, 1, here(date, at)});
            out.dates.push_back(date);
        }
        out.list.emplace_back(here(date, market.opens), here(date, market.closes));
    }
    return out;
}

std::vector<Held> bars_of(const Data& data, char unit) {
    std::vector<Held> out;
    for (std::size_t row = 0; row < data.rows.size(); ++row) {
        const int number = static_cast<int>(row) + 1;
        const bool opens = !row || period(unit, data.dates[row]) != period(unit, data.dates[row - 1]);
        if (opens) out.emplace_back(number, number);
        else out.back().second = number;
    }
    return out;
}

// These bars with their stamps, so many minutes behind the midnight of their first date.
std::vector<Bar> on_file(const Data& data, char unit, int behind_midnight) {
    std::vector<Bar> out;
    for (const auto& [first, last] : bars_of(data, unit))
        out.push_back({static_cast<double>(first), last + 0.25, first - 0.25, static_cast<double>(last),
                       static_cast<double>(last - first + 1),
                       here(data.dates[static_cast<std::size_t>(first) - 1], behind_midnight)});
    return out;
}

struct Request {
    char unit;
    bool ahead;
};
const std::vector<Request> all_requests{{'W', false}, {'M', false}, {'W', true}, {'M', true}};

struct Script final : source::PineStrategyHost {
    const std::size_t count;  // of the requests
    const bool during;
    std::vector<std::vector<Bar>> reads;
    std::vector<Held> rows;  // of each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Market& market, Way way)
        : count(way == Way::plain ? 2 : all_requests.size()), during(way == Way::made), now_(count) {
        set_syminfo_type("stock");
        set_syminfo_timezone(zone);
        set_syminfo_session(market.hours);
        if (market.regular) {
            set_syminfo_string("session_kind", "extended");
            set_syminfo_string("regular_hours", market.regular);
            set_syminfo_string("extended_hours", market.hours);
        }
        if (way != Way::plain) runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < count; ++i)
            register_security_eval(static_cast<int>(i), std::string(1, all_requests[i].unit), input_tf_,
                                   all_requests[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || all_requests[place].ahead) now_[place] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; during && i < count; ++i) {
            auto& service = runtime_contexts();
            const std::string timeframe(1, all_requests[i].unit);
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(timeframe, all_requests[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        rows.emplace_back(static_cast<int>(bar.open), static_cast<int>(bar.close));
    }

    std::vector<Bar> now_;
};

std::string text(int first, int last) { return std::to_string(first) + '-' + std::to_string(last); }

bool check(const Market& market, int behind_midnight, Chart chart, bool with_days, bool listed, Way way) {
    const auto name = std::string(market.hours) + (market.regular ? " with regular hours, stamped " : ", stamped ")
        + std::to_string(behind_midnight / 60)
        + " hours behind midnight, a chart " + chart_names[static_cast<int>(chart)]
        + (with_days ? ", the exchange's days beside it" : "") + (listed ? ", with a list of all trading days, " : ", ")
        + way_names[static_cast<int>(way)];
    const auto data = all_data(market);
    Script script(market, way);
    const auto beside = [&](char unit) {
        const auto bars = on_file(data, unit, behind_midnight);
        return script.set_native_security_feed(std::string(1, unit), bars.data(), static_cast<int>(bars.size()));
    };
    if ((!listed || script.set_symbol_calendar(data.list)) && (!with_days || beside('D')) && beside('W')
        && beside('M')) {
        const auto rows = chart == Chart::days ? on_file(data, 'D', behind_midnight) : data.rows;
        script.run(rows.data(), static_cast<int>(rows.size()), chart == Chart::days ? "1D" : "60",
                   chart == Chart::hours ? "60" : "1D");
    }
    if (!script.last_error().empty() || script.reads.size() < 40) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < script.count; ++i) {
        const auto bars = bars_of(data, all_requests[i].unit);
        for (std::size_t at = 0; at < script.reads.size(); ++at) {
            const auto [first, last] = script.rows[at];
            const Held* found = nullptr;
            for (const Held& bar : bars)
                // The month in which the data end isn't over.
                if (all_requests[i].ahead ? bar.first <= first
                                          : bar.second <= last && (all_requests[i].unit == 'W' || &bar != &bars.back()))
                    found = &bar;
            const auto& read = script.reads[at][i];
            const auto want = found ? text(found->first, found->second) : "nothing";
            const auto got = read.open > 0 ? text(static_cast<int>(read.open), static_cast<int>(read.close))
                                           : "nothing";
            if (want == got || wrong++ > 2) continue;
            std::cerr << "FAIL [" << name << "] \"" << all_requests[i].unit << '"'
                      << (all_requests[i].ahead ? " with lookahead" : "") << " on the chart bar of rows "
                      << text(first, last) << ": expected " << want << ", got " << got << '\n';
        }
    }
    if (wrong > 3) std::cerr << "     and " << wrong - 3 << " more\n";
    return wrong == 0;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const int behind_midnight : {0, 60, 180})
            for (const Chart chart : {Chart::hours, Chart::joined_days, Chart::days})
                for (const bool with_days : {false, true})
                    for (const bool listed : {false, true})
                        for (const Way way : {Way::written, Way::plain, Way::made}) {
                            if (with_days && chart == Chart::days) continue;  // its own rows are these days
                            // On a chart of shorter bars a request has the regular hours alone.
                            if (market.regular && chart != Chart::days) continue;
                            ok &= check(market, behind_midnight, chart, with_days, listed, way);
                        }
    return ok ? 0 : 1;
}
