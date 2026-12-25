#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

// A day "stamped at midnight, by the exchange's clock or at 00:00 UTC, carries only a date and counts as that one"
// (docs/pages/mtf.md). 00:00 UTC is 08:00 in Taiwan and in Shanghai. There it lies between the two parts of a date,
// behind its night and ahead of its day, and nothing trades. A day of an auxiliary feed that is stamped there counts
// among several days all the same, and for a day off the feed has no row. So on a chart of weeks "2D" and "3D" hold two
// and three days of the feed, also behind a day off of which nobody has told the run. With lookahead a chart bar shows
// those that hold its opening, up to their end, and without it the last ones that are over by its own end. A request in
// the script's text shows the same as one that the script makes while it runs. Before, none of these rows counted, and
// the hours alone told the dates: the day off was one of them, and behind it the requests held other days.
//
// Each row of such a feed is a date by itself, also where the days are stamped at their openings. Behind a day off the
// night doesn't trade, and the day opens with its day part. The row in front of the day off opens with its night then,
// and it isn't the night of that later day.
//
// The dates and the prices are made up: the k-th trading day of the year trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first = 21550;         // Monday, 1 January 2029, in days since 1970
constexpr int days_off[]{16, 36, 52};  // a Wednesday, a Tuesday and a Thursday, in days behind it
constexpr int data_begin = 7;          // with the second week. The count begins with the year.
constexpr int chart_ends = 84, feed_ends = 91;
bool trades(int day) {
    return day % 7 < 5 && std::find(std::begin(days_off), std::end(days_off), day) == std::end(days_off);
}

struct Market {
    const char* hours;
    int night, day;  // when the two parts of a date open, in minutes. Both exchanges are eight hours ahead of UTC.
};
constexpr Market markets[]{{"1500-0500,0845-1345", 900, 525}, {"2100-0230,0900-1015,1030-1130,1330-1500", 1260, 540}};

enum class Stamped { midnight_by_utc, midnight, opening };
constexpr const char* stamp_names[]{"midnight in UTC", "midnight", "their openings"};
Stamp stamp_of(const Market& market, Stamped stamped, int day) {
    const auto at = [](int on, int minutes) { return ((first + on) * 1440 - 480 + minutes) * 60'000; };
    if (stamped != Stamped::opening) return at(day, stamped == Stamped::midnight ? 0 : 480);
    // A Monday's night is Friday's evening. The evening of a day off has none.
    const int evening = day - (day % 7 ? 1 : 3);
    return trades(evening) ? at(evening, market.night) : at(day, market.day);
}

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

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 4>> looks;  // by chart bar: in the text with lookahead and without, then made so

    Script(const Market& market, std::string asked) : asked_(std::move(asked)) {
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    double made(bool ahead) {
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 3;
        const auto handle = service.get_or_create({place, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, asked_, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(true), made(false)}); }

    const std::string asked_;
    std::array<double, 2> known_{};
};

bool holds_its_days(const Market& market, int length, Stamped of_chart, Stamped of_days) {
    std::vector<Bar> chart, days;
    int count = 0;
    for (int day = 0; day < feed_ends; ++day) {
        if (!trades(day)) continue;
        const double price = ++count;
        if (day < data_begin) continue;
        days.push_back({price, price, price, price, 1, stamp_of(market, of_days, day)});
        if (day >= chart_ends) continue;  // the feed goes on behind the chart
        if (day % 7 == 0) chart.push_back({price, price, price, price, 1, stamp_of(market, of_chart, day)});
        chart.back().high = chart.back().close = price;
    }
    const auto asked = std::to_string(length) + "D";
    const auto name = std::string(market.hours) + ", a chart of weeks stamped at "
        + stamp_names[static_cast<int>(of_chart)] + " beside days at " + stamp_names[static_cast<int>(of_days)];
    Script script(market, asked);
    if (script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D"))
        script.run(chart.data(), static_cast<int>(chart.size()), "1W", "1W");
    if (!script.last_error().empty() || script.looks.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < 4; ++way) {
        const bool ahead = way % 2 == 0;
        // The data begin on the last one of two and of three days. With lookahead the first chart bar can lack these.
        for (std::size_t bar = ahead ? 1 : 0; bar + 1 < chart.size(); ++bar) {
            const int from = static_cast<int>(chart[bar].open), to = static_cast<int>(chart[bar].close);
            const int right = ahead ? ((from - 1) / length + 1) * length : to / length * length;
            const double got = script.looks[bar][way];
            if (got == right) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << asked << '"' << (ahead ? " with lookahead" : "")
                      << (way < 2 ? "" : ", made while it runs") << ", first on chart bar " << bar + 1 << " of "
                      << chart.size() << ": expected " << right << ", got " << got << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const int length : {2, 3}) {
            ok &= holds_its_days(market, length, Stamped::midnight_by_utc, Stamped::midnight_by_utc);
            ok &= holds_its_days(market, length, Stamped::midnight, Stamped::midnight_by_utc);
            ok &= holds_its_days(market, length, Stamped::opening, Stamped::opening);
        }
    return ok ? 0 : 1;
}
