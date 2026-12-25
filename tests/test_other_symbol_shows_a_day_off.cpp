#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart of weeks or months that the run joins from days can lack its last date: a Friday, or the last weekday of a
// month. A file of days doesn't say whether that was a day off or a day without a trade. But "on hours with a night
// apart, such as 1500-0500,0845-1345, the other symbol then has at most the night in front of that date and none of its
// day, so its market was closed as well. That night counts for the next date that trades" (docs/pages/mtf.md). So the
// chart bar ends with the day before, as if the run had been told of the day off. It shows none of that night, and an
// array of the next chart bar has all of it. That goes for a request in the script's text and for one that the script
// makes while it runs, and nothing warns.
//
// Where the other symbol trades on that date by day, the chart's symbol had no trade. Then the usual close stands, and
// the run says so once (`other_symbol_beside_unlisted_day`).
//
// A chart whose own hours have no night ends its bar there as well. The night in front of its next bar closes ahead of
// that bar then and stands in no array, as in any other week. So does a Friday that the run knows to end early.
//
// The dates and the prices are made up: each date trades at its number, counted from 1 on over all days of the week.
// The other symbol's data begin with the first date by day: April's bar opens ahead of the night in front of it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// From a Monday to a Friday. The last weekday of April is off, and a Friday in May.
constexpr Stamp first = on(4, 7), last = on(6, 27), month_end_off = on(4, 30), friday_off = on(5, 23);
constexpr double number_of(Stamp date) { return static_cast<double>(date - first + 1); }

struct Market {
    const char *hours, *zone;              // the other symbol's
    const char *chart_hours, *early;       // the chart's: the usual ones, and those of a day that lasts three hours
    int behind_utc;                        // in minutes
    int night, night_ends, opens, closes;  // the night from the evening of the date before on, and the day
    bool own_night;                        // whether the chart's hours have it, too
    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * minute; }
};
constexpr const char *taipei = "1500-0500,0845-1345", *two_parts = "1700-0100,0900-1500:23456";
constexpr Market markets[]{
    {taipei, "Etc/GMT-8", taipei, "1500-0500,0845-1145", -480, 900, 1740, 525, 825, true},
    {two_parts, "Etc/UTC", two_parts, "1700-0100,0900-1200", 0, 1020, 1500, 540, 900, true},
    {two_parts, "Etc/UTC", "0900-1500:23456", "0900-1200", 0, 1020, 1500, 540, 900, false}};

enum class Friday { off, told_off, without_a_trade, ends_early };
constexpr const char* friday_names[]{"off, nobody told", "off, told", "without a trade of the chart's symbol",
                                     "ends early, told"};

constexpr const char* other = "TEST:TWIN";

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) price = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// The dates of the other symbol that a chart bar shows: the last one in the text and as the script makes the request,
// and of an array the first and the last one and how many elements it has.
constexpr std::size_t looks = 5;
constexpr const char* look_names[looks]{"in the script's text", "made while it runs", "the first of an array",
                                        "the last of an array", "the elements of an array"};
struct Script final : source::PineStrategyHost {
    struct Row {
        double last_day;  // the number of the chart bar's last date
        std::array<double, looks> shown;
    };
    std::vector<Row> rows;

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.chart_hours);
        set_syminfo_type("futures");
        set_syminfo_string("tickerid", "TEST:OWN");
        runtime_contexts().enable_history();
    }

private:
    double made() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "60", service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string(other), std::string("60"), false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string(other), std::string("60"), input_tf_, false, false, false);
        register_security_lower_tf_eval(1, std::string(other), std::string("60"), input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (id == 0) known_ = bar.close;
        else elements_.push_back(bar.close);
    }
    void clear_security(int id) override { if (id == 1) elements_.clear(); }
    void on_source_bar(const Bar& bar) override {
        const bool any = !elements_.empty();
        rows.push_back({bar.close, {known_, made(), any ? elements_.front() : 0, any ? elements_.back() : 0,
                                    static_cast<double>(elements_.size())}});
        elements_.clear();
    }

    double known_ = 0;
    std::vector<double> elements_;
};

bool ends_with_its_last_day(const Market& market, const char* chart, bool at_closes, Friday friday) {
    std::vector<Bar> days, hours;
    std::vector<Stamp> ends;
    const auto off = [](Stamp date) { return date == month_end_off || date == friday_off; };
    const bool trades_there = friday == Friday::without_a_trade, early = friday == Friday::ends_early;
    std::array<int, 90> elements{};  // of the other symbol, by the number of the date
    Stamp before = first;            // the last date on which it traded, at first none
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 4) continue;
        const double number = number_of(date);
        const int closes = early && off(date) ? market.opens + 180 : market.closes;
        if (!off(date) || early)
            days.push_back({number, number, number, number, 1, market.at(date, at_closes ? closes : 0)});
        if (off(date) && !trades_there && !early) continue;
        const auto add = [&](Stamp from, Stamp until) {
            for (; from < until; from += 60 * minute) {
                hours.push_back({number, number, number, number, 1, from});
                ends.push_back(from + 60 * minute);
                ++elements[static_cast<std::size_t>(number)];
            }
        };
        if (before != date) add(market.at(before, market.night), market.at(before, market.night_ends));
        add(market.at(date, market.opens), market.at(date, closes));
        before = date;
    }
    Script script(market);
    bool taken = true;
    for (const std::int32_t date : {20310430, 20310523}) {
        if (friday == Friday::told_off) taken = taken && script.add_session_holiday(date);
        if (early) taken = taken && script.add_session_correction(date, market.early);
    }
    taken = taken && script.set_symbol_facts(other, "timezone", market.zone)
        && script.set_symbol_facts(other, "session", market.hours) && script.set_symbol_facts(other, "type", "futures")
        && script.set_symbol_feed(other, "60", hours.data(), ends.data(), static_cast<int>(hours.size()));
    if (taken) script.run(days.data(), static_cast<int>(days.size()), "1D", chart);
    const auto name = std::string("[") + market.chart_hours + " beside " + market.hours + ", a chart of " + chart
        + " from days at "
        + (at_closes ? "their closes" : "midnight") + ", the last date "
        + friday_names[static_cast<int>(friday)] + "] ";
    if (!taken || !script.last_error().empty() || script.rows.size() < 2) {
        std::cerr << "NOT COMPARED " << name << script.rows.size() << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t look = 0; look < looks; ++look) {
        double shown_before = 0;  // the last date that the chart bar before has
        // The data can end inside the last chart bar.
        for (std::size_t bar = 0; bar + 1 < script.rows.size(); ++bar) {
            const auto& row = script.rows[bar];
            // The usual close of a date without a trade lies behind the last day of the file.
            const Stamp date = first + static_cast<Stamp>(row.last_day) - 1;
            const double end = trades_there && off(date + 1) ? row.last_day + 1 : row.last_day;
            double first_shown = 0, count = 0;
            for (std::size_t number = static_cast<std::size_t>(shown_before) + 1; number <= end; ++number) {
                if (elements[number] && !first_shown) {
                    first_shown = static_cast<double>(number);
                    // Its night closes ahead of a chart bar that has none.
                    if (!market.own_night && bar > 0) count -= (market.night_ends - market.night) / 60;
                }
                count += elements[number];
            }
            const double right = look == 2 ? first_shown : look == 4 ? count : end;
            shown_before = end;
            if (row.shown[look] == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << look_names[look] << ", first on chart bar " << bar + 1 << " of "
                      << script.rows.size() << ", whose last day is date " << row.last_day << ": expected " << right
                      << ", got " << row.shown[look] << '\n';
            break;
        }
    }
    const std::string warnings = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const bool warns = warnings.find("\"other_symbol_beside_unlisted_day\"") != std::string::npos;
    if (warns != trades_there) {
        ok = false;
        std::cerr << "FAIL " << name << "expected " << (trades_there ? "the" : "no")
                  << " warning of an unlisted day, got " << warnings << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const char* const chart : {"1W", "1M"})
            for (const bool at_closes : {false, true})
                for (const Friday friday :
                     {Friday::off, Friday::told_off, Friday::without_a_trade, Friday::ends_early})
                    ok &= ends_with_its_last_day(market, chart, at_closes, friday);
    return ok ? 0 : 1;
}
