#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "Where a file stamps its weeks or months on the last date of the one before, as at 16:00 UTC, each counts for the
// next one and is over with it at the latest" (docs/pages/mtf.md). These files have volumes and prices of their own, so
// nothing shows the run where they are cut, and no later stamp says where the last bar ends. Without lookahead a
// request must not show that bar before its last price was there, nor any bar later than when its week or month is
// over. Release 1.16.0 shows the last bar of a file that is cut at 16:00 when the week or the month before it ends, and
// main does so in the script's own requests where the run has the list of all trading days. A file that is cut at the
// market's own midnight does the same as before. And a week that has only its Friday is stamped on a last date as well,
// but it is over with that Friday, for the bar in front of it isn't stamped so. On a market with a night apart from its
// day a week begins with the night behind the last day that traded, also over a Friday and a whole week off. If nobody
// has told the run of them, the hours count that night for the Friday, in the week before. The stamp inside the first
// day says which week the bar is, and it isn't over with that day. The dates and the prices are made up: the rows of an
// hour count from 1 on, and each trades at its number. A bar on file closes a quarter above the number of its last row.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day_ms = 24 * hour;
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);  // a Monday

struct Scene {
    const char* name;
    char unit;                   // of the file and of the request
    int cut;                     // the hour of the date before at which a week or a month begins there; 24: at midnight
    bool ends_early;             // whether the file has no bar of the week or month in which the data end
    bool at_first_rows = false;  // whether its bars are stamped at their first rows, else at the cut
    bool by_day = false;         // a share that trades by day, in the second week on the Friday alone; else a coin
    bool by_night = false;       // a future with a night apart from its day, and days off ahead of the last week
};
constexpr Scene scenes[]{
    {"months from 16:00 on", 'M', 16, false},
    {"months from 16:00 on, up to February", 'M', 16, true},
    {"months from 16:00 on, up to February, stamped at their first rows", 'M', 16, true, true},
    {"weeks from 16:00 on", 'W', 16, false},
    {"weeks from 16:00 on, up to the second one", 'W', 16, true},
    {"months from midnight on", 'M', 24, false},
    {"months from midnight on, up to February", 'M', 24, true},
    {"weeks of a share, the last one on file has only its Friday", 'W', 24, true, true, true},
    {"weeks stamped at noon of their first day, the last one behind a Friday and a week off", 'W', 24, false, false,
     false, true},
};

// Which week or month holds a date.
constexpr Stamp period(char unit, Stamp date) {
    return unit == 'W' ? (date - first_date) / 7 : native_calendar::native_civil_date(date).month;
}

struct Filed {
    Bar bar;
    int last, over;  // its last row, and that of its week or month
};
struct Data {
    std::vector<Bar> rows;
    std::vector<Filed> file;
    SessionDates list;
};
Data weeks_with_nights() {
    Data out;
    const auto trade = [&](Stamp from, int hours) {
        for (int at = 0; at < hours; ++at) {
            const auto price = static_cast<double>(out.rows.size() + 1);
            out.rows.push_back({price, price, price, price, 1, from + at * hour});
        }
    };
    Stamp before = first_date - 3;  // the last date that traded
    for (Stamp day = 0; day < 5 * 7; ++day) {
        if (day % 7 > 4 || (day > 17 && day < 28)) continue;
        const Stamp date = first_date + day;
        const auto first = static_cast<double>(out.rows.size() + 1);
        trade(before * day_ms + 15 * hour, 14);
        trade(date * day_ms + 9 * hour, 4);
        if (day % 7 == 0) out.file.push_back({{first, first, first, first, 5000, date * day_ms + 12 * hour}, 0, 0});
        Filed& week = out.file.back();
        week.last = week.over = static_cast<int>(out.rows.size());
        week.bar.high = week.bar.close = week.last + 0.25;
        before = date;
    }
    return out;
}
Data data_of(const Scene& scene) {
    if (scene.by_night) return weeks_with_nights();
    Data out;
    const int opens = scene.by_day ? 14 : 0, closes = scene.by_day ? 21 : 24;
    const Stamp days = scene.unit == 'W' ? 17 : 65, ahead = (24 - scene.cut) * hour;
    std::vector<Stamp> own;  // the week or month of each row by the market's dates
    Stamp held = 0;
    for (Stamp day = 0; day < days; ++day) {
        if (scene.by_day && (day % 7 > 4 || (day / 7 == 1 && day % 7 != 4))) continue;
        const Stamp date = first_date + day;
        out.list.emplace_back(date * day_ms + opens * hour, date * day_ms + closes * hour);
        for (int at = opens; at < closes; ++at) {
            const Stamp time = date * day_ms + at * hour;
            const int number = static_cast<int>(out.rows.size()) + 1;
            const double price = number;
            out.rows.push_back({price, price, price, price, 1, time});
            own.push_back(period(scene.unit, date));
            const Stamp there = (time + ahead) / day_ms, its = period(scene.unit, there);
            if (out.file.empty() || its != held) {
                const Stamp begins = scene.unit == 'W' ? there - (there - first_date) % 7
                                                       : there - native_calendar::native_civil_date(there).day + 1;
                const Stamp stamp = scene.at_first_rows ? time : begins * day_ms - ahead;
                out.file.push_back({{price, price, price, price, 5000, stamp}, number, number});
                held = its;
            }
            Filed& running = out.file.back();
            running.bar.high = running.bar.close = price + 0.25;
            running.last = number;
        }
    }
    if (scene.ends_early) out.file.pop_back();
    for (Filed& bar : out.file) {
        const auto its = own[static_cast<std::size_t>(bar.last) - 1];
        auto row = static_cast<std::size_t>(bar.last);
        while (row < own.size() && own[row] == its) ++row;
        bar.over = static_cast<int>(row);
    }
    return out;
}

// The request has one value, the number up to which the last whole bar goes.
struct Script final : source::PineStrategyHost {
    const std::string asked;
    const bool during;  // whether the request is made while the script runs
    std::vector<int> reads;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        int value = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete) value = static_cast<int>(bar.close);
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Scene& scene, bool made) : asked(1, scene.unit), during(made) {
        set_syminfo_type(scene.by_day ? "stock" : scene.by_night ? "futures" : "crypto");
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.by_day ? "1400-2100" : scene.by_night ? "1500-0500,0900-1300" : "24x7");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!during) register_security_eval(0, asked, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = static_cast<int>(bar.close);
    }
    void on_source_bar(const Bar&) override {
        if (during) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({0, asked, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(asked, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_ = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
    }

    int now_ = 0;
};

bool check(const Scene& scene, bool listed, bool during) {
    const auto name = std::string(scene.name) + (listed ? ", all days listed" : "")
        + (during ? ", made while it runs" : ", written in the script");
    const auto data = data_of(scene);
    std::vector<Bar> file;
    for (const Filed& bar : data.file) file.push_back(bar.bar);
    Script script(scene, during);
    if ((!listed || script.set_symbol_calendar(data.list))
        && script.set_native_security_feed(script.asked, file.data(), static_cast<int>(file.size())))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", "60");
    if (!script.last_error().empty() || script.reads.size() != data.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << data.rows.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    // Nothing tells whether the bar that the data end with goes on.
    for (std::size_t at = 0; at + 1 < data.rows.size(); ++at) {
        const int row = static_cast<int>(at) + 1, got = script.reads[at];
        int there = 0, over = 0;  // the last bar whose last price was there, and the last one that must be over
        for (const Filed& bar : data.file) {
            if (bar.last <= row) there = bar.last;
            if (bar.over <= row) over = bar.last;
        }
        if (got == there || got == over || wrong++) continue;
        std::cerr << "FAIL [" << name << "] on row " << row << ": expected the bar up to row " << over;
        if (there != over) std::cerr << " or " << there;
        std::cerr << ", got the one up to " << got;
    }
    if (wrong) std::cerr << "; wrong on " << wrong << " rows\n";
    return !wrong;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const bool listed : {false, true})
            for (const bool during : {false, true})
                if (!scene.by_night || !listed) ok &= check(scene, listed, during);  // a list would tell the week off
    return ok ? 0 : 1;
}
