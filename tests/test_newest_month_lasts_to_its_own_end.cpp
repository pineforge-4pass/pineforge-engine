#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The days of a chart can be cut at the midnight of another place, at 23:00 here, where the market trades from 17:00 on
// the evening before up to 16:00. The exchange's own months beside them have all of their sessions, and each has the
// stamp of the day in which it opens. March opens on the evening of Monday, 28 February, and that day begins at 23:00
// on the 27th.
//
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end. With lookahead on, it
// sees the period that holds the chart bar's start" (docs/pages/mtf.md). Nothing on file ends the newest month. By its
// stamp March began in February, and by the length of that one it was over on Sunday, 27 March. From there on a request
// without lookahead had the last price of March, days ahead of its time. But March lasts up to the close of its own
// last session, on Thursday, the 31st. Whether that ends with the last chart bar nothing tells, so this one isn't
// asked.
//
// The dates and the prices are made up: the k-th hour of trading trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour, cut = 23 * hour;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2033, month, day); }
// From a Monday to a Thursday, the last day of March. The list of all trading days goes on behind the data.
constexpr Stamp first_date = on(1, 3), last_date = on(3, 31), last_listed = on(4, 14);
// The day in which March opens, and with which February ends.
constexpr Stamp shared_day = on(2, 27) * whole_day + cut;

// Each bar has the number of its first hour and of its last one for its opening and its close.
struct Data {
    std::vector<Bar> days, months;
    std::vector<std::pair<Stamp, Stamp>> list;
};
Data data_of_the_market() {
    Data out;
    int number = 0;
    const auto add = [&](std::vector<Bar>& bars, bool begins, Stamp stamp) {
        const auto price = static_cast<double>(number);
        if (begins) bars.push_back({price, price, price, price, 0, stamp});
        bars.back().high = bars.back().close = price;
        bars.back().volume += 1;
    };
    int month = 0;
    for (Stamp date = first_date; date <= last_listed; ++date) {
        if ((date + 3) % 7 > 4) continue;
        const Stamp opens = date * whole_day - 7 * hour, closes = date * whole_day + 16 * hour;
        out.list.emplace_back(opens, closes);
        const int its = native_calendar::native_civil_date(date).month;
        for (Stamp time = opens; time < closes && date <= last_date; time += hour) {
            ++number;
            const Stamp day = (time - cut) / whole_day * whole_day + cut;
            add(out.days, out.days.empty() || out.days.back().timestamp != day, day);
            add(out.months, its != month, day);
            month = its;
        }
    }
    return out;
}

struct Request {
    bool ahead, made;  // with lookahead; made while the script runs, else in its text
};
constexpr Request requests[]{{false, false}, {false, true}, {true, false}, {true, true}};

struct Script final : source::PineStrategyHost {
    std::vector<double> now = std::vector<double>(std::size(requests));  // the close that each request shows
    std::vector<std::vector<double>> looks;                             // by chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double close = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) close = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("1700-1600:23456");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(requests); ++i)
            if (!requests[i].made)
                register_security_eval(static_cast<int>(i), std::string("M"), input_tf_, requests[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || requests[at].ahead) now[at] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < std::size(requests); ++i) {
            if (!requests[i].made) continue;
            const auto handle = service.get_or_create({1 + i, "M", service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(std::string("M"), requests[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now[i] = dynamic_cast<const Made&>(service.published(handle)).close;
        }
        looks.push_back(now);
    }
};

bool check(bool listed) {
    const auto data = data_of_the_market();
    const std::string name = listed ? "with the list of all trading days" : "nothing told";
    Script script;
    if (script.set_native_security_feed("M", data.months.data(), static_cast<int>(data.months.size()))
        && (!listed || script.set_symbol_calendar(data.list)))
        script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", "1D");
    if (!script.last_error().empty() || data.months.size() != 3 || script.looks.size() != data.days.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected 3 months, " << data.days.size()
                  << " chart bars and no error, got " << data.months.size() << ", " << script.looks.size() << " and '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < std::size(requests); ++i) {
        const double want = data.months[requests[i].ahead ? 2 : 1].close;
        std::size_t asked = 0, wrong = 0;
        for (std::size_t bar = 0; bar + 1 < data.days.size(); ++bar) {
            if (data.days[bar].timestamp <= shared_day) continue;
            ++asked;
            const double got = script.looks[bar][i];
            if (got == want || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"M\"" << (requests[i].ahead ? " with lookahead" : "")
                      << (requests[i].made ? ", made while the script runs" : "") << ", on the chart bar from "
                      << data.days[bar].open << " to " << data.days[bar].close << ": expected " << want << ", got "
                      << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of the " << asked << " chart bars behind the one with which February"
                     " ends\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool listed : {false, true}) ok &= check(listed);
    return ok ? 0 : 1;
}
