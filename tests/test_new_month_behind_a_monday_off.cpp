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

// Each bar of a chart of months can be stamped at the last close in front of it. The last weekday of a month can be a
// Monday that is off, and nobody has told the run. Then the bar of the next month has the stamp of the Friday before,
// and by the hours that Monday comes first behind it, a day of the month that is over. The newest bar of a file has no
// later one that tells its month. But each month has one bar, so this one begins with the first day behind the Monday.
//
// So several months that end with the one in front of it are over without it, and no chart bar of theirs shows a price
// of the new month: "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end. With
// lookahead on, it sees the period that holds the chart bar's start" (docs/pages/mtf.md). That goes for hours whose
// Monday opens on Friday's evening as for any others, whether the bars beside the chart are the exchange's own days or
// a second feed, wherever these are stamped, and whether they end with the old month or go on into the new one. It
// goes for a request in the script's text as for one that the script makes while it runs.
//
// The dates and the prices are made up. The months count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// The chart begins with July 2030, and its newest bar is that of July 2031.
constexpr Stamp first_date = on(2030, 6, 3), monday_off = on(2031, 6, 30), last_date = on(2031, 7, 4);
constexpr int newest_month = 13;
int month_of(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<int>(civil.year - 2030) * 12 + civil.month - 6;  // June 2030 is 0
}

struct Market {
    const char *hours, *zone;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date
    bool friday;        // whether a Monday opens on Friday's evening instead of Sunday's

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(date - (friday && weekday(date) == 0 ? 2 : 0), opens); }
};
constexpr Market markets[]{{"1500-0500,0845-1345", "Etc/GMT-8", -480, -540, 825, true},
                           {"1900-0745,0830-1320:23456", "Etc/GMT+6", 360, -300, 800, false},
                           {"1800-1700", "Etc/GMT+5", 300, -360, 1020, false},
                           {"0930-1600", "Etc/GMT+5", 300, 570, 960, false}};

// What lies beside the chart, and where its days are stamped.
enum class Beside { own_at_openings, own_at_closes, second_at_openings, second_at_closes };
constexpr const char* names[]{"the exchange's days at their openings", "the exchange's days at their closes",
                              "a second feed of days at their openings", "a second feed of days at their closes"};
bool at_closes(Beside kind) { return kind == Beside::own_at_closes || kind == Beside::second_at_closes; }
bool of_exchange(Beside kind) { return kind == Beside::own_at_openings || kind == Beside::own_at_closes; }

constexpr int counts[]{2, 3, 6};  // so many months are asked together, and June ends each of them
constexpr std::size_t asked = std::size(counts), ways = 4;  // with lookahead and without it, in the text and then made
using Looks = std::array<double, asked * ways>;

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar

    explicit Script(const Market& market) {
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

    static std::string timeframe(std::size_t request) { return std::to_string(counts[request]) + "M"; }
    double made(std::size_t request, bool ahead) {
        const auto wanted = timeframe(request);
        auto& service = runtime_contexts();
        const std::uint64_t place = 2 * request + (ahead ? 2 : 1);
        const auto handle = service.get_or_create({place, wanted, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(wanted, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t request = 0; request < asked; ++request)
            for (const int ahead : {0, 1})
                register_security_eval(static_cast<int>(2 * request) + ahead, timeframe(request), input_tf_,
                                       ahead == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 == 1) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        Looks now{};
        for (std::size_t request = 0; request < asked; ++request)
            for (const std::size_t ahead : {0, 1}) {
                now[request * ways + ahead] = known_[2 * request + ahead];
                now[request * ways + 2 + ahead] = made(request, ahead == 1);
            }
        looks.push_back(now);
    }

    std::array<double, 2 * asked> known_{};
};

bool check(const Market& market, Beside kind, bool goes_on) {
    std::vector<Bar> months, days;
    Stamp close = market.at(first_date - 3, market.closes);
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4 || date == monday_off) continue;
        const int month = month_of(date);
        const double number = month;
        const Bar bar{number, number, number, number, 1, close};
        if (month > static_cast<int>(months.size())) months.push_back(bar);
        close = market.at(date, market.closes);
        if (month == newest_month && !goes_on) continue;
        days.push_back(bar);
        days.back().timestamp = at_closes(kind) ? close : market.opening(date);
    }
    const auto name = std::string("[") + market.hours + ", " + names[static_cast<int>(kind)]
        + (goes_on ? ", also of the new month] " : ", up to the last one of the old month] ");
    Script script(market);
    const bool taken = of_exchange(kind)
        ? script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()))
        : script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D");
    if (taken) script.run(months.data(), static_cast<int>(months.size()), "1M", "1M");
    if (!script.last_error().empty() || script.looks.size() != months.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << months.size() << " chart bars, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < asked; ++request)
        for (std::size_t way = 0; way < ways; ++way) {
            const bool ahead = way % 2 == 1;
            for (int month = 1; month < newest_month; ++month) {
                const int before = (month - 1) / counts[request] * counts[request], whole = before + counts[request];
                const double want = ahead || whole == month ? whole : before;
                const double shown = script.looks[static_cast<std::size_t>(month) - 1][request * ways + way];
                if (shown == want) continue;
                ok = false;
                std::cerr << "FAIL " << name << '"' << counts[request] << "M\" "
                          << (ahead ? "with lookahead" : "without it") << (way < 2 ? "" : ", made while it runs")
                          << ", first on the month " << month << ": expected " << want << ", got " << shown << '\n';
                break;
            }
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Beside kind : {Beside::own_at_openings, Beside::own_at_closes, Beside::second_at_openings,
                                  Beside::second_at_closes})
            for (const bool goes_on : {false, true}) ok &= check(market, kind, goes_on);
    return ok ? 0 : 1;
}
