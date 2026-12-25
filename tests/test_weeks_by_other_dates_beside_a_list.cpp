#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A source in another place can count the exchange's weeks and months by its own dates. The midnight there is 14:00 at
// this exchange, behind the close, and the chart's days have it for their stamps: Tuesday's session has the date of the
// Monday there. So such a week holds the sessions from Tuesday to Monday, and such a month those from its second day up
// to the first one of the next month. A list of all trading days has the exchange's own weeks and months. But "each of
// its bars lasts from its stamp to the next one, and no hours and no list end it sooner" (docs/pages/mtf.md): on Friday
// the week still has Monday's session in front of it.
//
// So no chart bar shows a bar on file that goes on behind it, and with lookahead none that begins behind the opening of
// the chart bar. A new one can come with the next chart bar, and until then the one before it stays. That is so whether
// the script's text names the request or the script makes it while it runs, where a day opens on its date or on the
// evening before, and where a Monday is off, so that the week on file begins with the list's one and still ends later.
// With an evening a month that begins on a Saturday is stamped inside Monday's session, which isn't asked here. There
// each stamp could also close the day of its own date, as Friday's could, for Monday's session opens an hour behind it.
// The days off say that none does: each of them has a bar stamped on it, and the last day ahead of it has none.
//
// In the other half of the year that midnight is 13:00, inside the last hour of a session. The exchange's own months
// can have the stamps of their first days there, and then April's lies inside March's last session. "`2M` is made of
// two months. It ends with the last of them, at any hour at which the file cuts it" (the same page), and so does `3M`.
//
// The dates and the prices are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_date = on(1, 7), last_date = on(5, 30);                   // from a Tuesday to a Friday
constexpr Stamp days_off[]{on(3, 10), on(5, 1)};  // a Monday, and a Thursday with which a month would begin
bool trades(Stamp date) {
    return weekday(date) < 5 && std::find(std::begin(days_off), std::end(days_off), date) == std::end(days_off);
}

struct Market {
    const char* hours;
    int opens, closes;  // in minutes from midnight of the date, eight hours ahead of UTC
    bool night;         // one apart from the day, up to 5:00. A Monday's opens on Friday's evening

    static Stamp at(Stamp date, int minutes) { return (date * 1440 - 480 + minutes) * 60'000; }
    Stamp opening(Stamp date) const { return at(night && weekday(date) == 0 ? date - 2 : date, opens); }
    // The date there: that of the last midnight ahead of the opening.
    Stamp other_date(Stamp date) const { return !night ? date - 1 : weekday(date) == 0 ? date - 3 : date - 1; }
};
constexpr Market markets[]{{"0900-1330", 540, 810, false}, {"1500-0500,0845-1345", -540, 825, true}};

// The first date of the week or month that holds this one.
Stamp begin_of(bool month, Stamp date) {
    if (!month) return date - weekday(date);
    const auto civil = native_calendar::native_civil_date(date);
    return on(static_cast<int>(civil.month), 1);
}

using Looks = std::array<double, 4>;  // without lookahead and with it, in the text and then made while the script runs

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar

    Script(const Market& market, std::string timeframe) : asked_(std::move(timeframe)) {
        set_syminfo_timezone("Etc/GMT-8");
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
    // A generated script keeps a second value of a request, and asks which one to read.
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || id == 1) current_[place] = bar.close;
        if (current_request_delivery(id).eligible) selected_[place] = current_[place];
    }
    void on_source_bar(const Bar&) override {
        Looks look{};
        for (const int id : {0, 1}) {
            const auto place = static_cast<std::size_t>(id);
            const bool selected = current_request_read(id).action == source::PineRequestReadAction::Selected;
            look[place] = selected ? selected_[place] : current_[place];
            look[place + 2] = made(id == 1);
        }
        looks.push_back(look);
    }

    const std::string asked_;
    std::array<double, 2> current_{}, selected_{};
};

bool check(const Market& market, const std::string& asked) {
    // Three months are made of the exchange's own ones, in the other half of the year and without a day off.
    const bool quarter = asked == "3M", month = quarter || asked == "1M";
    const int other_midnight = quarter ? 780 : 840;  // in minutes at the exchange
    std::vector<Bar> rows, file;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<double> closes;     // of the bars that the request can show
    std::vector<std::size_t> held;  // by day: the place of its own one
    Stamp begun = 0;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!trades(date) && !(quarter && weekday(date) < 5)) continue;
        const double number = static_cast<double>(rows.size() + 1);
        const Stamp there = market.other_date(date), begins = begin_of(month, quarter ? date : there);
        if (file.empty() || begins != begun) {
            file.push_back({number, number, number, number, 0, Market::at(quarter ? there : begins, other_midnight)});
            if (!quarter || begins == on(4, 1) || closes.empty()) closes.push_back(number);
        }
        begun = begins;
        file.back().high = file.back().close = closes.back() = number;
        file.back().volume += 1;
        rows.push_back({number, number, number, number, 1, Market::at(there, other_midnight)});
        list.emplace_back(market.opening(date), Market::at(date, market.closes));
        held.push_back(closes.size() - 1);
    }
    const auto name = std::string("[") + market.hours + ", \"" + asked + "\"] ";
    Script script(market, asked);
    if (script.set_symbol_calendar(list)
        && script.set_native_security_feed(month ? "1M" : "1W", file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    // What a request can show at the latest on this day. The bar with which the data begin can be missing.
    const auto shows = [&](std::size_t day, bool ahead) {
        const bool over = day + 1 == held.size() || held[day + 1] != held[day];
        const auto place = held[day] + (ahead || over ? 1 : 0);  // one behind the bar that it shows
        return place ? closes[place - 1] : 0;
    };
    bool ok = true;
    for (std::size_t way = 0; way < Looks{}.size(); ++way) {
        const bool ahead = way % 2 == 1;
        for (std::size_t day = 0; day + 1 < rows.size(); ++day) {
            const double newest = shows(day, ahead), before = day ? shows(day - 1, ahead) : 0;
            const double shown = script.looks[day][way];
            if (shown == newest || shown == before || (shown == 0 && newest == closes[0])) continue;
            ok = false;
            std::cerr << "FAIL " << name << (ahead ? "with lookahead" : "without it")
                      << (way < 2 ? "" : ", made while it runs") << ", first on day " << day + 1 << ": expected "
                      << newest << " or " << before << ", got " << shown << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = check(markets[0], "1M");
    for (const Market& market : markets) ok &= check(market, "1W");
    ok &= check(markets[1], "3M");
    return ok ? 0 : 1;
}
