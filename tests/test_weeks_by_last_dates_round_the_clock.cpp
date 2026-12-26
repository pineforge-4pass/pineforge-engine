#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Round the clock a day ends where the next one opens, so its stamp can be either, and the exchange's weeks and months
// tell the run which one it is (docs/pages/mtf.md). But many files date a week by its Sunday, as pandas does, or a
// month by its last day. Such a bar closes with the day that has its stamp, though that day only opens there. So this
// is no sign that the chart's days end at their stamps. If the run took it for one, each week and month would come a
// day late. A week that ends at a Monday's midnight still says that the chart's days end at theirs.
//
// So on a chart of days a request for a week or a month shows the last one that is over with the chart bar, from the
// second one on. It is so whether the run is told the timeframe of the chart or finds it, and whether the request
// stands in the script or is made while it runs. A chart that comes in as such weeks or months itself, beside the
// exchange's days, goes on showing the last day of its own bar, and none of the bar behind it. The dates and the prices
// are made up: the days count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp day = 86'400'000;
constexpr Stamp on(int month, int date) { return native_calendar::native_civil_days(2031, month, date); }

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<double, double>> looks;  // by chart bar: of the script's text, and made while it runs

    explicit Script(std::string timeframe) : asked_(std::move(timeframe)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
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
                if (complete) price = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    double made() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known_ = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.emplace_back(known_, made()); }

    const std::string asked_;
    double known_ = 0;
};

enum class Stamped { last_day, first_day, end };  // of a week or a month: by one of its dates, or where it ends
struct Scene {
    const char* name;
    bool days_end;  // whether each day of the chart is stamped where it ends, and not where it opens
    Stamped stamped;
};
const Scene scenes[]{{"days at their openings, each bar on file by its last date", false, Stamped::last_day},
                     {"days at their openings, each bar on file by its first date", false, Stamped::first_day},
                     {"days at their ends, each bar on file at its end", true, Stamped::end}};

bool check(const Scene& scene, bool months, bool told) {
    // From a Monday to a Sunday, or whole months.
    const Stamp first = months ? on(3, 1) : on(3, 3), last = months ? on(12, 31) : on(11, 30);
    const auto period_of = [&](Stamp date) {
        return months ? static_cast<Stamp>(native_calendar::native_civil_date(date).month) : (date + 3) / 7;
    };
    std::vector<Bar> rows, file;
    for (Stamp date = first; date <= last; ++date) {
        const auto number = static_cast<double>(date - first + 1);
        rows.push_back({number, number, number, number, 1, (scene.days_end ? date + 1 : date) * day});
        if (date == first || period_of(date) != period_of(date - 1)) file.push_back(rows.back());
        file.back().high = file.back().close = number;
        if (scene.stamped == Stamped::first_day && file.back().open == number) file.back().timestamp = date * day;
        if (scene.stamped == Stamped::last_day) file.back().timestamp = date * day;
        if (scene.stamped == Stamped::end) file.back().timestamp = (date + 1) * day;
    }
    const char* const asked = months ? "1M" : "1W";
    const std::string name = std::string("[") + asked + ", " + scene.name + ", the chart's timeframe "
        + (told ? "told" : "not told") + "] ";
    Script script(asked);
    if (script.set_native_security_feed(asked, file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), told ? "1D" : "", told ? "1D" : "");
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    double due = 0;
    int over = 0;
    for (Stamp date = first; date <= last; ++date) {
        const auto place = static_cast<std::size_t>(date - first);
        if (date == last || period_of(date + 1) != period_of(date)) {
            due = rows[place].close;
            ++over;
        }
        const auto [in_text, made] = script.looks[place];
        if (over < 2 || (in_text == due && made == due)) continue;
        std::cerr << "FAIL " << name << "chart bar " << place + 1 << ": expected the close of day " << due << ", got "
                  << in_text << " in the text and " << made << " made while it runs\n";
        return false;
    }
    return true;
}

bool check_own_dates(bool months) {
    const Stamp first = months ? on(3, 1) : on(3, 3), last = months ? on(12, 31) : on(11, 30);
    std::vector<Bar> rows, days;
    Stamp held = -1;
    for (Stamp date = first; date <= last; ++date) {
        const auto number = static_cast<double>(date - first + 1);
        days.push_back({number, number, number, number, 1, date * day});
        const Stamp period = months ? static_cast<Stamp>(native_calendar::native_civil_date(date).month)
                                    : (date + 3) / 7;
        if (std::exchange(held, period) != period) rows.push_back(days.back());
        rows.back().high = rows.back().close = number;
        rows.back().timestamp = date * day;
    }
    const char* const chart = months ? "1M" : "1W";
    const std::string name = std::string("[1D on a chart of ") + chart + " by its last dates] ";
    Script script("1D");
    if (script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), chart, chart);
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t bar = 1; bar < rows.size(); ++bar) {
        const auto [in_text, made] = script.looks[bar];
        if (in_text == rows[bar].close && made == rows[bar].close) continue;
        std::cerr << "FAIL " << name << "chart bar " << bar + 1 << ": expected the close of day " << rows[bar].close
                  << ", got " << in_text << " in the text and " << made << " made while it runs\n";
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool months : {false, true}) ok = check_own_dates(months) && ok;
    for (const Scene& scene : scenes)
        for (const bool months : {false, true})
            for (const bool told : {true, false}) ok = check(scene, months, told) && ok;
    return ok ? 0 : 1;
}
