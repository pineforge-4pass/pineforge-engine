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

// Each bar of a chart of weeks can be stamped at the last close in front of it, such as Friday's. A market can be off
// for a whole week, too, and nobody has told the run. Then the bar behind that week has the stamp of two Fridays
// before, and by the hours it would open in the week that was off. But the daily bars of a second feed show which days
// trade, wherever they are stamped: the bar begins with the first one behind its stamp.
//
// So two weeks that are counted together hold the one in front of the gap alone, and no request for them shows the
// week behind it there: "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end.
// With lookahead on, it sees the period that holds the chart bar's start" (docs/pages/mtf.md). Without lookahead the
// two weeks can show with the one in front of the gap or with the next one. That is so whether the script's text names
// the request or the script makes it while it runs.
//
// The dates and the prices are made up. The weeks that trade count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
// Mondays. Two weeks are counted from the year's first one on, and the fourth week is off.
constexpr Stamp first_week = on(1, 6), last_week = on(3, 24), week_off = on(1, 27);

struct Market {
    const char *hours, *zone;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", 300, 570, 960},
                           {"1900-0745,0830-1320:23456", "Etc/GMT+6", 360, -300, 800}};
// Where the second feed stamps its days.
enum class Days { opening, midnight, own_close };

using Looks = std::array<double, 4>;  // without lookahead and with it, in the text and then made while the script runs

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

    double made(bool ahead) {
        static const std::string asked = "2W";
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 1;
        const auto handle = service.get_or_create({place, asked, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int id : {0, 1}) register_security_eval(id, "2W", input_tf_, id == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) known_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back({known_[0], known_[1], made(false), made(true)}); }

    std::array<double, 2> known_{};
};

bool check(const Market& market, Days stamped) {
    std::vector<Bar> weeks, days;
    std::vector<Stamp> pairs;  // which two weeks hold each of these
    Stamp close = market.at(first_week - 3, market.closes);
    for (Stamp week = first_week; week <= last_week; week += 7) {
        if (week == week_off) continue;
        const double number = static_cast<double>(weeks.size() + 1);
        weeks.push_back({number, number, number, number, 5, close});
        pairs.push_back((week - first_week) / 14);
        for (Stamp date = week; date < week + 5; ++date) {
            close = market.at(date, market.closes);
            const Stamp stamp = stamped == Days::opening ? market.at(date, market.opens)
                : stamped == Days::midnight ? market.at(date, 0) : close;
            days.push_back({number, number, number, number, 1, stamp});
        }
    }
    const char* const where = stamped == Days::opening ? "their openings"
        : stamped == Days::midnight ? "midnight" : "their closes";
    const auto name = std::string("[") + market.hours + ", days stamped at " + where + "] ";
    Script script(market);
    if (script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D"))
        script.run(weeks.data(), static_cast<int>(weeks.size()), "1W", "1W");
    if (!script.last_error().empty() || script.looks.size() != weeks.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << weeks.size() << " chart bars, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    // The number of the last week that trades in the two weeks of this place, or 0 ahead of the first ones.
    const auto last_of = [&](Stamp pair) {
        double last = 0;
        for (std::size_t week = 0; week < pairs.size() && pairs[week] <= pair; ++week)
            last = static_cast<double>(week + 1);
        return last;
    };
    bool ok = true;
    for (std::size_t way = 0; way < Looks{}.size(); ++way) {
        const bool ahead = way % 2 == 1;
        for (std::size_t week = 0; week + 1 < weeks.size(); ++week) {
            const double number = static_cast<double>(week + 1), whole = last_of(pairs[week]);
            const double before = last_of(pairs[week] - 1), want = ahead || whole == number ? whole : before;
            const double shown = script.looks[week][way];
            if (shown == want || (!ahead && shown == before)) continue;
            ok = false;
            std::cerr << "FAIL " << name << "\"2W\" " << (ahead ? "with lookahead" : "without it")
                      << (way < 2 ? "" : ", made while it runs") << ", first on the week " << number << ": expected "
                      << want << (ahead ? "" : " or the pair before") << ", got " << shown << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Days stamped : {Days::opening, Days::midnight, Days::own_close}) ok &= check(market, stamped);
    return ok ? 0 : 1;
}
