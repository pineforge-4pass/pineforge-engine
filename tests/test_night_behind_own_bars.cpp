#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Hours can have a night ahead of the day, as 1500-0500,0845-1345. It trades right behind the day before: Monday's on
// Friday's evening and, as recorded on TradingView, that of the date behind a day off on the evening in front of it.
// There it is part of the later date's bar, whether or not the run is told of the day off. So on a chart that is run
// from the exchange's own daily bars "a day counts as the date on which it trades" (docs/pages/mtf.md), however the
// file stamps it: with lookahead off a shorter request ends each bar with the last trades of its day part, and an
// array has the rows of its night and of its day, and none of the next night. A list of all trading days can have the
// night of a Monday on Sunday's evening instead, and then the week begins with that Monday all the same. The dates and
// the prices are made up: the rows of half an hour count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes - 480) * 60'000; }

// From a Monday to a Friday. A Wednesday, a Monday and a Friday in between are off, and nobody tells the run.
constexpr Stamp first = on(1, 8), last = on(2, 16), off[]{on(1, 17), on(1, 29), on(2, 9)};
constexpr int night = 28, day_part = 10, rows_of_a_day = night + day_part;  // from 15:00 and from 8:45 on
constexpr int night_opens = 900, day_opens = 525, day_closes = 825;         // in minutes from midnight on

enum Stamped { own_close, own_midnight, utc_midnight };
constexpr const char* stamp_names[]{"their own close", "midnight of the exchange", "midnight in UTC"};
constexpr Stamp stamp_of(Stamped stamped, Stamp date) {
    return stamped == own_close ? at(date, day_closes) : stamped == own_midnight ? at(date, 0) : date * 86'400'000;
}

struct Shown {
    int from = 0, to = 0;
    bool operator==(const Shown& other) const { return from == other.from && to == other.to; }
};
Shown rows_of(const Bar& bar) { return {static_cast<int>(bar.open), static_cast<int>(bar.close)}; }

struct Script final : source::PineStrategyHost {
    struct Look {
        Shown written, made, array;
    };
    std::vector<Look> looks;

    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown shown;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) shown = rows_of(bar); }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(std::string timeframe) : asked_(std::move(timeframe)) {
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1500-0500,0845-1345");
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked_, input_tf_, false, false);
        if (asked_ == "60") register_security_lower_tf_eval(1, asked_, input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 0 && complete) now_.written = rows_of(bar);
        if (id != 1) return;
        if (security_lower_tf_sub_bar_index(id) == 0) now_.array.from = rows_of(bar).from;
        now_.array.to = rows_of(bar).to;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        now_.made = dynamic_cast<Made&>(service.published(handle)).shown;
        looks.push_back(now_);
    }

    const std::string asked_;
    Look now_;
};

bool ran(const std::string& name, bool taken, Script& script, const std::vector<Bar>& days) {
    if (taken) script.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    if (taken && script.last_error().empty() && script.looks.size() == days.size()) return true;
    std::cerr << "NOT COMPARED [" << name << "]: expected " << days.size() << " bars and no error, got "
              << script.looks.size() << " and '" << script.last_error() << "'\n";
    return false;
}

bool shows(const std::string& name, const char* what, std::size_t bar, const Shown& want, const Shown& got) {
    if (want == got) return true;
    std::cerr << "FAIL [" << name << "] " << what << " on bar " << bar + 1 << ": expected the rows " << want.from
              << " to " << want.to << ", got " << got.from << " to " << got.to << '\n';
    return false;
}

bool check_nights(Stamped stamped) {
    std::vector<Bar> days, rows;
    Stamp before = first - 3;  // the Friday whose evening is the first night
    for (Stamp date = first; date <= last; ++date) {
        if ((date + 3) % 7 >= 5 || std::find(std::begin(off), std::end(off), date) != std::end(off)) continue;
        const auto open = static_cast<double>(rows.size() + 1);
        for (int row = 0; row < rows_of_a_day; ++row) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1,
                            row < night ? at(before, night_opens + row * 30)
                                        : at(date, day_opens + (row - night) * 30)});
        }
        const auto close = static_cast<double>(rows.size());
        days.push_back({open, close, open, close, 1, stamp_of(stamped, date)});
        before = date;
    }

    Script script("60");
    const auto name = std::string("days stamped at ") + stamp_names[stamped];
    const bool taken = script.set_aux_security_feed(rows.data(), static_cast<int>(rows.size()), "30");
    if (!ran(name, taken, script, days)) return false;
    bool ok = true;
    // The rows of a file's first night can lie ahead of its first bar.
    for (std::size_t bar = 1; bar < days.size(); ++bar) {
        const int end = static_cast<int>(bar + 1) * rows_of_a_day;
        const auto& look = script.looks[bar];
        ok &= shows(name, "\"60\"", bar, {end - 1, end}, look.written);
        ok &= shows(name, "\"60\" made in the run", bar, {end - 1, end}, look.made);
        ok &= shows(name, "the array of \"60\"", bar, {end - rows_of_a_day + 1, end}, look.array);
    }
    return ok;
}

// Without days off. Each night lies on the evening right before its date, Monday's on Sunday's. A day opens at an odd
// number and closes at the next one. The list goes on for a week behind the bars.
// It can be told whole or, as a program in C does, day by day.
bool check_list(Stamped stamped, bool day_by_day) {
    constexpr int week = 5, bars = 3 * week;
    std::vector<Bar> days;
    SessionDates::Values listed;
    for (int day = 0; day < bars + week; ++day) {
        const Stamp date = first + day / week * 7 + day % week;
        listed.emplace_back(at(date - 1, night_opens), at(date, day_closes));
        const double open = 2 * day + 1, close = open + 1;
        if (day < bars) days.push_back({open, close, open, close, 1, stamp_of(stamped, date)});
    }

    Script script("W");
    const auto name = std::string("on a list told ") + (day_by_day ? "day by day" : "whole") + ", days stamped at "
        + stamp_names[stamped];
    bool taken = true;
    if (day_by_day) {
        script.set_syminfo_metadata("symbol_calendar_days", static_cast<double>(listed.size()));
        for (std::size_t day = 0; day < listed.size(); ++day) {
            const auto place = std::to_string(day);
            script.set_syminfo_metadata("symbol_calendar_open:" + place, static_cast<double>(listed[day].first));
            script.set_syminfo_metadata("symbol_calendar_close:" + place, static_cast<double>(listed[day].second));
        }
    } else {
        taken = script.set_symbol_calendar(listed);
    }
    if (!ran(name, taken, script, days)) return false;
    bool ok = true;
    for (std::size_t bar = 0; bar < days.size(); ++bar) {
        const int over = static_cast<int>(bar + 1) / week;  // so many weeks
        const Shown want = over ? Shown{2 * week * (over - 1) + 1, 2 * week * over} : Shown{};
        ok &= shows(name, "\"W\"", bar, want, script.looks[bar].written);
        // Without shorter bars nothing tells whether days stamped at 13:45 end there or open behind it. A week that is
        // asked for in the run waits for the next bar then.
        if (stamped == own_close) continue;
        ok &= shows(name, "\"W\" made in the run", bar, want, script.looks[bar].made);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Stamped stamped : {own_close, own_midnight, utc_midnight}) {
        ok &= check_nights(stamped);
        for (const bool day_by_day : {false, true}) ok &= check_list(stamped, day_by_day);
    }
    return ok ? 0 : 1;
}
