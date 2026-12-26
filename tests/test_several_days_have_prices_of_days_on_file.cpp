#include "native_htf_subscriptions_fixture.hpp"

#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A week without bars of its own is made of the exchange's days, and "so is a request of several days, such as `2D`"
// (docs/pages/mtf.md): with the first one's opening, the last one's close, the highest high, the lowest low and the
// volume of all. It is the same for a program's series (docs/pages/native-engine.md, "Authoritative bars").
//
// Which days make one bar is another question, and each asks it in its own way: a script counts the trading dates of
// the year, a program every date. The market is made up. A row trades at its number, and no bar of the exchange has a
// price or a volume of the rows, so each value tells whose it is.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp first = native_calendar::native_civil_days(2030, 1, 1);  // a Tuesday
constexpr int opens = 9, closes = 15;                                    // o'clock, from Monday to Friday
constexpr int rows_until = 31, known_until = 45;                         // of January, counted on behind its end
constexpr int wednesday = 16;

struct Asked {
    const char* timeframe;
    int days;
    bool ahead;  // with lookahead
};
constexpr Asked requests[]{{"2D", 2, false}, {"2D", 2, true}, {"3D", 3, false}, {"3D", 3, true}};
using Shown = std::array<std::optional<Bar>, std::size(requests)>;  // on one bar of the chart

struct Market {
    std::string name;
    const char* chart;       // the timeframe of the rows
    int off;                 // a date without trading of which the run is told, or 0
    std::vector<int> dates;  // the trading dates, also some behind the rows
    std::vector<Bar> rows, file;
    std::vector<int> date_of;  // of each row

    Market(const char* timeframe, int day_off)
        : name(std::string("rows of ") + timeframe + (day_off ? ", a day off" : ", no day off")), chart(timeframe),
          off(day_off) {
        double number = 0;
        for (int date = 1; date <= known_until; ++date) {
            if (date == off || (first + date - 1 + 3) % 7 > 4) continue;
            dates.push_back(date);
            if (date > rows_until) continue;
            const Stamp opening = ((first + date - 1) * 24 + opens) * hour;
            const double begins = number + 1;
            for (int at = opens; at < closes; ++at) {
                ++number;
                if (timeframe != std::string("60")) continue;
                rows.push_back({number, number, number, number, 1, opening + (at - opens) * hour});
                date_of.push_back(date);
            }
            if (timeframe != std::string("60")) {
                rows.push_back({begins, number, begins, number, number - begins + 1, opening});
                date_of.push_back(date);
            }
            file.push_back({begins - 0.5, number + 0.75, begins - 0.75, number + 0.5, 1000.0 + date, opening});
        }
    }

    // The number of the bar of so many days that holds this date.
    int bar_of(int date, int days, bool every_date) const {
        const auto place = std::lower_bound(dates.begin(), dates.end(), date) - dates.begin();
        return (every_date ? date - 1 : static_cast<int>(place)) / days;
    }

    // What is right on this row: the bar that holds it, or without lookahead the last one that is over by its end.
    // None before the first one is. `whole` says whether the rows hold all of its days.
    std::optional<Bar> right_on(std::size_t row, const Asked& asked, bool every_date, bool& whole) const {
        const int date = date_of[row];
        const auto of = [&](int one) { return bar_of(one, asked.days, every_date); };
        int shown = of(date);
        const auto last = [&](int bar) {
            const auto its = std::find_if(dates.rbegin(), dates.rend(), [&](int one) { return of(one) == bar; });
            return its == dates.rend() ? 0 : *its;
        };
        const bool ends = last(shown) == date && (row + 1 == rows.size() || date_of[row + 1] != date);
        whole = true;
        if (!asked.ahead && !ends) {
            do --shown;
            while (shown >= 0 && !last(shown));  // two days can be a Saturday and a Sunday
        } else if (last(shown) > rows_until) {
            whole = false;
        }
        std::optional<Bar> joined;
        for (std::size_t day = 0; day < file.size(); ++day) {
            if (of(dates[day]) != shown) continue;
            const Bar& its = file[day];
            if (!joined) {
                joined = its;
                continue;
            }
            joined->high = std::max(joined->high, its.high);
            joined->low = std::min(joined->low, its.low);
            joined->close = its.close;
            joined->volume += its.volume;
        }
        return joined;
    }
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Shown> shown;

    explicit Script(bool made) : during_(made) {
        if (made) runtime_contexts().enable_history();
    }

private:
    // What generated code builds for a request that a script makes while it runs.
    struct Request final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        std::optional<Bar> bar;

        explicit Request(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& now, bool) { bar = now; }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    std::optional<Bar> ask(std::size_t place) {
        const auto& asked = requests[place];
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place + 1, asked.timeframe, service.active_context()}, [&] {
            return std::make_unique<Request>(make_runtime_security_cursor(asked.timeframe, asked.ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Request&>(service.published(handle)).bar;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t place = 0; !during_ && place < std::size(requests); ++place)
            register_security_eval(static_cast<int>(place), requests[place].timeframe, input_tf_,
                                   requests[place].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || requests[place].ahead) now_[place] = bar;
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t place = 0; during_ && place < std::size(requests); ++place) now_[place] = ask(place);
        shown.push_back(now_);
    }

    const bool during_;  // whether the requests are made while the script runs
    Shown now_;
};

class Program final : public NativeStrategyHost {
public:
    std::vector<Shown> shown;

private:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        Shown now;
        for (std::size_t place = 0; place < std::size(requests); ++place)
            if (const auto bar = native_series_bar(place)) now[place] = *bar;
        shown.push_back(now);
    }
};

bool same(const std::optional<Bar>& a, const std::optional<Bar>& b) {
    return a.has_value() == b.has_value()
        && (!a || (a->open == b->open && a->high == b->high && a->low == b->low && a->close == b->close
                   && a->volume == b->volume));
}

std::string text(const std::optional<Bar>& bar) {
    if (!bar) return "nothing";
    const auto number = [](double value) {
        auto digits = std::to_string(value);
        return digits.substr(0, digits.find('.') + 3);
    };
    return "open " + number(bar->open) + ", high " + number(bar->high) + ", low " + number(bar->low) + ", close "
        + number(bar->close) + ", volume " + number(bar->volume);
}

bool agrees(const Market& market, const std::string& who, bool every_date, const std::vector<Shown>& shown,
            const std::string& error) {
    if (!error.empty() || shown.size() != market.rows.size()) {
        std::cerr << "NOT COMPARED [" << market.name << ", " << who << "]: expected " << market.rows.size()
                  << " chart bars, got " << shown.size() << "; '" << error << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t place = 0; place < std::size(requests); ++place) {
        const auto& asked = requests[place];
        int compared = 0, wrong = 0;
        for (std::size_t row = 0; row < shown.size(); ++row) {
            bool whole = false;
            const auto right = market.right_on(row, asked, every_date, whole);
            if (!whole) continue;  // the data end inside this bar
            ++compared;
            if (same(right, shown[row][place]) || wrong++) continue;
            std::cerr << "FAIL [" << market.name << ", " << who << "] " << asked.timeframe
                      << (asked.ahead ? " with lookahead" : "") << " on chart bar " << row + 1 << " of " << shown.size()
                      << ": expected " << text(right) << "; got " << text(shown[row][place]) << '\n';
        }
        if (!compared) std::cerr << "NOT COMPARED [" << market.name << ", " << who << "] " << asked.timeframe << '\n';
        if (wrong) std::cerr << "  so on " << wrong << " of " << compared << " chart bars\n";
        ok &= compared > 0 && wrong == 0;
    }
    return ok;
}

bool check_script(const Market& market, bool during) {
    Script script(during);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0900-1500");
    script.set_syminfo_type("futures");
    const bool taken = (!market.off || script.add_session_holiday(20300100 + market.off))
        && script.set_native_security_feed("1D", market.file.data(), static_cast<int>(market.file.size()));
    if (taken) script.run(market.rows.data(), static_cast<int>(market.rows.size()), market.chart, market.chart);
    return agrees(market, during ? "a script, requests made during the run" : "a script, registered requests", false,
                  script.shown, script.last_error());
}

bool check_program(const Market& market) {
    auto spec = l6_fixture::base_spec(market.chart, market.chart, "runs-of-days-on-file");
    spec.type = "futures";
    spec.session = "0900-1500";
    for (const auto& asked : requests) {
        NativeTimeframeSubscription series;
        series.tf = asked.timeframe;
        series.lookahead = asked.ahead;
        spec.subscriptions.push_back(series);
    }
    NativeTimeframeSubscription days;
    days.tf = "1D";
    days.authoritative_bars = market.file;
    spec.subscriptions.push_back(days);
    Program program;
    const auto setup = program.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "NOT COMPARED [" << market.name << ", a program]: the run wasn't set up\n";
        return false;
    }
    program.run(market.rows.data(), static_cast<int>(market.rows.size()), market.chart, market.chart);
    return agrees(market, "a program", true, program.shown, program.last_error());
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* const chart : {"60", "1D"}) {
        for (const int off : {0, wednesday}) {
            const Market market(chart, off);
            for (const bool during : {false, true}) ok &= check_script(market, during);
        }
        ok &= check_program(Market(chart, 0));
    }
    return ok ? 0 : 1;
}
