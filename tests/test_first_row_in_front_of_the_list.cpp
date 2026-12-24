#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file of days can stamp each of them at the last close in front of it, a Monday's at Friday's. The exchange's own
// weeks or months beside it tell that by their prices. Hours with a night apart from the day count Friday's evening for
// the Monday, and a list of all trading days can open that Monday on Sunday's evening instead. The first row of such a
// file is stamped in front of the whole list. It is that of the first day on the list all the same, and it opens as the
// list says. So the first week and the first month have one opening for all of their days. Without lookahead a request
// shows them from their last day on: "a chart bar sees the last period that has ended by the chart bar's end"
// (docs/pages/mtf.md). With two openings the week was over with its first day, and the request showed the price of its
// last one there.
//
// So it is with a list and without one, for a request in the script's text and for one that the script makes while it
// runs. The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// The data begin with February's first weekday, a Monday, and end with April's second Friday.
constexpr Stamp first_date = on(2, 3), last_date = on(4, 11);

struct Market {
    const char *hours, *zone;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date; the evening before opens it

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
};
constexpr Market markets[]{{"1900-0745,0830-1320:23456", "Etc/GMT+6", 360, -300, 800},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -480, -540, 825},
                           {"1800-1700", "Etc/GMT+5", 300, -360, 1020},
                           {"0930-1600", "Etc/GMT+5", 300, 570, 960}};

enum class Stamped { midnight, midnight_utc };
constexpr const char* stamp_names[]{"midnight", "midnight in UTC"};

// Which day, week or month holds a date.
Stamp period(const std::string& timeframe, Stamp date) {
    return timeframe == "1M" ? static_cast<Stamp>(native_calendar::native_civil_date(date).month)
        : (date - first_date) / 7;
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
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(false), made(true)}); }

    const std::string asked_;
    std::array<double, 2> known_{};
};

bool check(const Market& market, const std::string& asked, bool listed, Stamped file_stamped) {
    std::vector<Stamp> dates;
    std::vector<Bar> rows, file;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = first_date, before = first_date - 3; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        const double number = static_cast<double>(dates.size() + 1);
        rows.push_back({number, number, number, number, 1, market.at(before, market.closes)});
        if (dates.empty() || period(asked, before) != period(asked, date))
            file.push_back({number, number, number, number, 0,
                            file_stamped == Stamped::midnight ? market.at(date, 0) : date * 86'400'000});
        file.back().high = file.back().close = number;
        file.back().volume += 1;
        list.emplace_back(market.at(date, market.opens), market.at(date, market.closes));
        dates.push_back(date);
        before = date;
    }
    const auto name = std::string("[") + market.hours + ", days at the last closes in front, \"" + asked
        + "\" on file at " + stamp_names[static_cast<int>(file_stamped)] + (listed ? ", all trading days told" : "")
        + "] ";
    Script script(market, asked);
    if ((!listed || script.set_symbol_calendar(list))
        && script.set_native_security_feed(asked, file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t way = 0; way < Looks{}.size(); ++way) {
        const bool ahead = way % 2 == 1;
        for (std::size_t bar = 0; bar < dates.size(); ++bar) {
            // The last day of the requested bar that holds this day, or without lookahead of the last one that is over.
            const Stamp next = dates[bar] + (weekday(dates[bar]) == 4 ? 3 : 1);
            std::size_t last = bar + 1;  // counted from 1
            if (ahead)
                while (last < dates.size() && period(asked, dates[last]) == period(asked, dates[bar])) ++last;
            else
                while (last > 0 && period(asked, dates[last - 1]) == period(asked, next)) --last;
            const double right = static_cast<double>(last), shown = script.looks[bar][way];
            if (shown == right) continue;
            ok = false;
            std::cerr << "FAIL " << name << (ahead ? "with lookahead" : "without it")
                      << (way < 2 ? "" : ", made while it runs") << ", first on day " << bar + 1 << " of "
                      << dates.size() << ": expected the price of day " << right << ", got " << shown << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const char* const asked : {"1W", "1M"})
            for (const bool listed : {false, true})
                for (const Stamped file : {Stamped::midnight, Stamped::midnight_utc})
                    ok &= check(market, asked, listed, file);
    return ok ? 0 : 1;
}
