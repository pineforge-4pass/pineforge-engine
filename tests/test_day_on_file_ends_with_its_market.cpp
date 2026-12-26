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

// A market can close inside an hour. With the hours 0920-1535 the last row of an hour opens at 15:20 and is over at
// 15:35, with its market and not an hour later. So is the exchange's own bar of that day, and "with lookahead off, a
// chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md). A chart of days that the
// run joins from such rows shows with "D" the exchange's bar of its own date on each bar.
//
// It does so beside every file. The prices of a file can show that each of its bars lasts from its stamp up to the next
// one. For this a single session that the hours don't foresee can be enough, such as a Saturday's of which nobody has
// told the run, beside hours that change on a later date. Then all bars of the file last up to the end of their last
// rows, and such a row ends with its market there, too. A file of another seller shows none of this, and a chart of
// ready days has its own bars.
//
// Left open is the one chart bar that holds the Friday and the Saturday: it can show either. The hours, the dates and
// the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Stamp first = on(1, 7), last = on(5, 3);  // a Monday and a Friday
constexpr Stamp saturday = on(3, 9), monday_off = on(3, 25);

struct Hours {  // in minutes from the midnight of a date; the night lies on the evening of the trading date before
    int night_opens, night_closes, opens, closes;
};
struct Market {
    const char *name, *text;
    Hours hours, from_that_monday;  // and from the Monday on that is off, if it is
    bool saturday, off;
};
constexpr Market markets[]{
    {"a Saturday with a bar of its own", "0920-1535", {0, 0, 560, 935}, {0, 0, 560, 935}, true, false},
    {"a Saturday, and later a day of whole hours", "0920-1535:23456#20300325/0920-1520:23456", {0, 0, 560, 935},
     {0, 0, 560, 920}, true, false},
    {"new hours of a night and a day behind a day off",
     "1640F-0610U0850-1555:3456|1640F3-0610F2U0850-1555:2#20300325/1710F-0610U0850-1551:3456|1710F3-0610F2U0850-1551:2",
     {1000, 1810, 530, 955}, {1030, 1810, 530, 951}, false, true},
};

struct Tape {
    std::vector<Bar> rows, days;    // of an hour each at the most, and the exchange's own bars, stamped at their openings
    std::vector<std::size_t> ends;  // by day, how many rows there are up to its end
};
Tape tape_of(const Market& market, bool same_prices) {
    Tape tape;
    Stamp before = first - 3;  // the trading date before
    for (Stamp date = first; date <= last; ++date) {
        const bool weekend = ((date + 3) % 7 + 7) % 7 > 4;
        if (weekend ? !market.saturday || date != saturday : market.off && date == monday_off) continue;
        const auto& hours = date < monday_off ? market.hours : market.from_that_monday;
        const auto begin = tape.rows.size();
        const auto add = [&](Stamp day, int from, int to) {
            for (int at = from; at < to; at += 60) {
                const auto price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price + 0.5, price, price + 0.5, static_cast<double>(1 + tape.rows.size() % 7),
                                     (day * 1440 + at) * minute});
            }
        };
        add(before, hours.night_opens, hours.night_closes);
        add(date, hours.opens, hours.closes);
        before = date;
        const auto& opening = tape.rows[begin];
        const auto close = tape.rows.back().close;
        double volume = 0;
        for (auto row = begin; row < tape.rows.size(); ++row) volume += tape.rows[row].volume;
        tape.days.push_back({opening.open, close, opening.open, close, volume, opening.timestamp});
        if (!same_prices) {
            auto& other = tape.days.back();
            other.open = other.low -= 0.25;
            other.close = other.high += 0.25;
            other.volume *= 3;
        }
        tape.ends.push_back(tape.rows.size());
    }
    return tape;
}

class Script final : public source::PineStrategyHost {
public:
    struct Look {
        Stamp opens;
        double close;
    };
    std::vector<Look> looks;  // on each chart bar what "D" shows

    explicit Script(bool during) : during_(during) {
        if (during) runtime_contexts().enable_history();
    }

private:
    // What generated code builds for a request that a script makes while it runs.
    struct Request final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double close = 0;

        explicit Request(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) close = bar.close; }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!during_) register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        if (during_) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, "D", service.active_context()}, [&] {
                return std::make_unique<Request>(make_runtime_security_cursor("D", false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_ = dynamic_cast<const Request&>(service.published(handle)).close;
        }
        looks.push_back({bar.timestamp, now_});
    }

    const bool during_;  // whether the request is made while the script runs
    double now_ = 0;
};

bool check(const Market& market, const char* rows_of, const char* chart, bool same_prices, bool during) {
    auto tape = tape_of(market, same_prices);
    if (rows_of == std::string("1D")) {
        tape.rows = tape.days;
        for (std::size_t day = 0; day < tape.ends.size(); ++day) tape.ends[day] = day + 1;
    }
    const auto& [rows, days, ends] = tape;
    const auto name = std::string("[") + market.name + ", a chart of " + chart + " from rows of " + rows_of
        + (same_prices ? ", the rows' own prices" : ", another seller's prices") + (during ? ", asked during the run] " : "] ");
    Script script(during);
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.text);
    bool taken = !market.off || script.add_session_holiday(20300325);
    taken = script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size())) && taken;
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), rows_of, chart);
    const auto& looks = script.looks;
    if (!taken || !script.last_error().empty() || looks.size() + 1 < days.size()) {
        std::cerr << "NOT COMPARED " << name << looks.size() << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    const auto row_from = [&, &all = rows](Stamp ms) {
        return static_cast<std::size_t>(std::lower_bound(all.begin(), all.end(), ms,
            [](const Bar& row, Stamp at) { return row.timestamp < at; }) - all.begin());
    };
    std::size_t wrong = 0;
    std::string words;
    for (std::size_t bar = 0; bar < looks.size(); ++bar) {
        const auto from = row_from(looks[bar].opens);
        const auto until = bar + 1 < looks.size() ? row_from(looks[bar + 1].opens) : tape.rows.size();
        const auto over_by = [&, &all = ends](std::size_t row) {  // how many days are over so many rows on
            return static_cast<std::size_t>(std::upper_bound(all.begin(), all.end(), row) - all.begin());
        };
        const auto over = over_by(until);
        const auto close_of = [&, &all = days](std::size_t count) { return count ? all[count - 1].close : 0.0; };
        const double got = looks[bar].close;
        if (got == close_of(over) || (over - over_by(from) == 2 && got == close_of(over - 1))) continue;
        if (!wrong++)
            words = "on chart bar " + std::to_string(bar + 1) + " of " + std::to_string(looks.size()) + " D closes at "
                + std::to_string(got) + ", expected " + std::to_string(close_of(over));
    }
    if (wrong) std::cerr << "FAIL " << name << words << "; so on " << wrong << " bars\n";
    return !wrong;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const bool during : {false, true}) {
            for (const char* const chart : {"1D", "60"}) ok &= check(market, "60", chart, true, during);
            ok &= check(market, "60", "1D", false, during);
            ok &= check(market, "1D", "1D", true, during);
        }
    return ok ? 0 : 1;
}
