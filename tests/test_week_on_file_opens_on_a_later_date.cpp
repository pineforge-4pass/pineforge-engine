#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A share can go through a date without a trade in its regular hours and still have a late one. The exchange's own
// bars (strategy_set_native_security_feed) have the regular hours alone. So where a week or a month begins with
// such dates, its bar on file opens on a later one. With lookahead on it "shows from the first chart bar that opens
// then or later. Until then the one before it stays" (docs/pages/mtf.md). The list of all trading days names the
// first dates all the same. A request showed the new week with Monday's late bar: prices of the days to come.
//
// It is the same whether the exchange's bars are weeks, months or the days of which a request makes them, at which
// hour they are stamped, whether the run is told the regular hours, and where the chart ends. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Date 0 is Monday, 1 September 2031. October begins on date 30, a Wednesday, and the file ends with it, on date 60.
// The list goes on for two weeks. The market trades from 06:00 to 18:00, with the regular hours from 09:00 to 15:00.
constexpr int file_ends = 61, list_ends = 75, october = 30, opens = 6, regular_opens = 9, closes = 18;
constexpr Stamp at(int date, int hour) {
    return ((native_calendar::native_civil_days(2031, 9, 1) + date) * 24 + hour) * 3'600'000;
}
// The first two dates of the second week and of October have only their last hour.
constexpr bool late_alone(int date) { return date == 7 || date == 8 || date == 30 || date == 31; }

struct Scene {
    const char *file, *asks;  // the timeframes of the exchange's bars and of the request
    bool listed, told;        // whether the run has the list of all trading days, and the regular hours
    int stamped;              // the hour at which the exchange stamps its bars
    int until;                // the chart ends with this date, and the file goes on
};

enum Way : std::size_t { written, written_gaps, made, made_gaps, inside, ways };
constexpr const char* names[ways]{"written in the script", "written in the script, with gaps", "made during the run",
                                  "made during the run, with gaps", "inside of a \"240\""};
using Shown = std::array<double, ways>;

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    const bool gaps;
    double now = 0;

    Made(source::PineRuntimeSecurityCursor of, bool with_gaps) : cursor(std::move(of)), gaps(with_gaps) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { now = bar.close; }, [&] { if (gaps) now = 0; });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Chart final : source::PineStrategyHost {
    std::vector<Shown> shown;  // by chart bar

    explicit Chart(const char* timeframe) : asked_(timeframe) { runtime_contexts().enable_history(); }

private:
    const std::string asked_;
    Shown now_{};

    double make(std::size_t site, bool gaps) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({site, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, true, gaps, false), gaps);
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).now;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(written, asked_, input_tf_, true, false);
        register_security_eval(written_gaps, asked_, input_tf_, true, true);
        register_security_eval(inside, std::string("240"), input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto way = static_cast<std::size_t>(id);
        if (way != inside) {
            now_[way] = bar.close;
            return;
        }
        const double inner = make(ways, false);
        if (complete) now_[inside] = inner;
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)] = 0; }
    void on_source_bar(const Bar&) override {
        now_[made] = make(made, false);
        now_[made_gaps] = make(made_gaps, true);
        shown.push_back(now_);
    }
};

bool check(const Scene& scene) {
    // A week or a month, by its first and its last date on file.
    std::vector<std::pair<int, int>> periods;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<std::pair<int, int>> times;  // the date and the hour of each row
    std::vector<Bar> rows, official;
    const bool weeks = std::string(scene.asks) == "W", of_days = std::string(scene.file) == "D";
    const auto number = [&](int date) { return weeks ? date / 7 : date < october ? 0 : 1; };
    for (int date = 0; date < list_ends; ++date) {
        if (date % 7 > 4) continue;
        list.emplace_back(at(date, opens), at(date, closes));
        if (date >= file_ends) continue;
        for (int hour = late_alone(date) ? closes - 1 : opens; date <= scene.until && hour < closes; ++hour) {
            const double price = 100 + static_cast<double>(rows.size()) / 100;
            rows.push_back({price, price, price, price, 1, at(date, hour)});
            times.emplace_back(date, hour);
        }
        if (late_alone(date)) continue;
        const bool first = periods.empty() || number(date) != number(periods.back().first);
        if (first) periods.emplace_back(date, date);
        else periods.back().second = date;
        if (first || of_days) official.push_back({500, 600, 400, 500, 1000, at(date, scene.stamped)});
        official.back().close = 500.0 + date;
    }

    const auto name = std::string("\"") + scene.asks + "\" beside the exchange's \"" + scene.file + "\", stamped at "
        + std::to_string(scene.stamped) + ":00, " + (scene.listed ? "days listed" : "no list") + ", "
        + (scene.told ? "" : "no ") + "regular hours told, up to date " + std::to_string(scene.until);
    Chart chart(scene.asks);
    chart.set_syminfo_type("stock");
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("0600-1800");
    const bool ready = chart.set_syminfo_string("session_kind", "extended")
        && chart.set_syminfo_string("extended_hours", "0600-1800")
        && (!scene.told || chart.set_syminfo_string("regular_hours", "0900-1500"))
        && (!scene.listed || chart.set_symbol_calendar(list))
        && chart.set_native_security_feed(scene.file, official.data(), static_cast<int>(official.size()));
    if (ready) chart.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!ready || chart.last_run_status() != 0 || !chart.last_error().empty() || chart.shown.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " chart bars without an error, got "
                  << chart.shown.size() << ", '" << chart.last_error() << "'\n";
        return false;
    }

    // A stamp at midnight is only a date. Told of the regular hours, the run goes by these.
    const std::pair<int, int> from{0, scene.told || scene.stamped ? regular_opens : opens};
    const auto newest = [&](const std::pair<int, int>& time) {
        double close = 0;
        for (const auto& [first, last] : periods)
            if (std::pair(first, from.second) <= time) close = 500.0 + last;
        return close;
    };
    bool ok = true;
    for (std::size_t way = 0; way < ways; ++way) {
        for (std::size_t bar = 0; bar < rows.size(); ++bar) {
            const auto [date, hour] = times[bar];
            // What the bar of four hours asks is compared on the late bars alone, beside weeks and months on file.
            if (way == inside && (of_days || !late_alone(date))) continue;
            double expected = newest(times[bar]);
            // With gaps on only the chart bar that opens it shows it.
            const bool gaps = way == written_gaps || way == made_gaps;
            if (gaps && bar > 0 && newest(times[bar - 1]) == expected) expected = 0;
            const double got = chart.shown[bar][way];
            if (got == expected) continue;
            std::cerr << "FAIL " << name << ", " << names[way] << ", on the chart bar of date " << date << " at "
                      << hour << ":00: expected " << expected << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    constexpr const char* files[][2]{{"W", "W"}, {"M", "M"}, {"D", "W"}, {"D", "M"}};
    bool ok = true;
    for (const auto& [file, asks] : files)
        for (const bool listed : {true, false})
            for (const bool told : {false, true})
                for (const int stamped : {0, regular_opens})
                    for (const int until : {39, 31, 8}) ok = check({file, asks, listed, told, stamped, until}) && ok;
    return ok ? 0 : 1;
}
