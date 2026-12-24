#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can stamp each of its daily bars at the close of the bar's own day, as at 17:00 beside 1800-1700, Friday's on
// Friday, and a week or a month at the close of its last one. Such a bar holds the trading from the opening of its
// first day up to its stamp. "With lookahead off, a chart bar sees the last period that has ended by the chart bar's
// end" (docs/pages/mtf.md), and here that end is the stamp. So Monday's bar shows none of Tuesday's prices, and a week
// none of the next one's: not in a request that is made while the script runs, and not in one of another symbol.
// `time_close` is the stamp, too. A file that stamps each bar at the close in front of it, Monday's on Sunday, or at
// its opening shows the same. Where a week begins, the stamps tell the two closes apart. The rows of a file's first bar
// can lie ahead of its stamp, and that bar isn't asked here. The dates and the prices are made up: the rows of half an
// hour count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

enum class Stamped { own_close, close_before, opening };
struct File {
    const char *hours, *type;
    int opens, closes;  // in minutes from the midnight of a day's own date; an evening before it is negative
    Stamped stamped;
    constexpr int rows() const { return (closes - opens) / 30; }  // of each day
};
constexpr File files[]{
    {"1800-1700", "futures", -360, 1020, Stamped::own_close},
    {"1800-1700:23456", "futures", -360, 1020, Stamped::own_close},
    {"1700-1600", "futures", -420, 960, Stamped::own_close},
    {"0930-1600", "stock", 570, 960, Stamped::own_close},
    {"1800-1700", "futures", -360, 1020, Stamped::close_before},
    {"1800-1700", "futures", -360, 1020, Stamped::opening},
};

// A minute of a date. Date 0 is Monday, 1 January 2029, and the days are the weekdays from it on.
constexpr std::int64_t first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp at(int date, int minutes) { return ((first_date + date) * 1440 + minutes) * 60'000; }
constexpr int date_of(int day) { return day / 5 * 7 + day % 5; }

// Which week or month holds a day.
int period(const std::string& timeframe, int day) {
    if (timeframe == "1D") return day;
    if (timeframe == "1W") return day / 5;
    return native_calendar::native_civil_date(first_date + date_of(day)).month;
}

// The first and the last row of what a request shows at the end of `day`.
std::string expected(const File& file, const std::string& asked, int day) {
    const int last = (day + 1) * file.rows();
    const int width = asked == "60" ? 2 : asked == "240" ? 8 : file.rows();
    const int left = file.rows() % width;  // of the day's last bar, which its close cuts
    return std::to_string(last - (left ? left : width) + 1) + '-' + std::to_string(last);
}
std::string rows_of(const Bar& bar) {
    if (bar.volume <= 0) return "nothing";
    return std::to_string(static_cast<int>(bar.open)) + '-' + std::to_string(static_cast<int>(bar.close));
}

// The bars of the file itself.
struct Chart {
    std::string timeframe;
    std::vector<Bar> bars;
    std::vector<int> ends;  // the last day of each
};
Chart chart_of(const File& file, const std::string& timeframe, int days) {
    Chart chart{timeframe, {}, {}};
    for (int first = 0; first < days; first = chart.ends.back() + 1) {
        int last = first;
        while (period(timeframe, last + 1) == period(timeframe, first)) ++last;
        const double open = first * file.rows() + 1, close = (last + 1) * file.rows();
        const Stamp stamp = file.stamped == Stamped::own_close ? at(date_of(last), file.closes)
            : file.stamped == Stamped::opening ? at(date_of(first), file.opens) : at(date_of(first) - 1, file.closes);
        chart.bars.push_back({open, close, open, close, 1, stamp});
        chart.ends.push_back(last);
    }
    return chart;
}

// The rows beside the chart, and the hours and the days of another symbol that trades like it.
struct Beside {
    std::vector<Bar> rows, hours, days;
    std::vector<Stamp> hour_ends, day_ends;
};
Beside beside(const File& file, int days) {
    Beside out;
    for (int day = 0; day < days; ++day)
        for (int row = 0; row < file.rows(); ++row) {
            const auto k = static_cast<double>(out.rows.size() + 1);
            const int minutes = file.opens + row * 30;
            out.rows.push_back({k, k, k, k, 1, at(date_of(day), minutes)});
            const auto take = [&](std::vector<Bar>& bars, std::vector<Stamp>& ends, bool opens) {
                if (opens) {
                    bars.push_back(out.rows.back());
                    ends.emplace_back();
                }
                bars.back().high = bars.back().close = k;
                ends.back() = at(date_of(day), minutes + 30);
            };
            take(out.hours, out.hour_ends, row % 2 == 0);
            take(out.days, out.day_ends, row == 0);
        }
    return out;
}

struct Script final : source::PineStrategyHost {
    const std::vector<std::string> asked;
    const bool other;  // requests of another symbol; those of the chart's own one are made while the script runs
    struct Read {
        Stamp time, closes;
        std::vector<Bar> shown;
    };
    std::vector<Read> reads;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar shown{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete) shown = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const File& file, std::vector<std::string> requests, bool of_another)
        : asked(std::move(requests)), other(of_another), now_(asked.size()) {
        set_syminfo_type(file.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(file.hours);
        runtime_contexts().enable_history();
    }

private:
    Bar make(std::uint64_t place, const std::string& timeframe) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).shown;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        const std::string symbol = "TEST:OTHER";
        for (std::size_t i = 0; other && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), symbol, asked[i], input_tf_, false, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; !other && i < asked.size(); ++i) now_[i] = make(i, asked[i]);
        reads.push_back({bar.timestamp, chart_time_close(), now_});
    }

    std::vector<Bar> now_;
};

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

bool check(const File& file, const Chart& chart, const Beside& finer, const std::vector<std::string>& asked,
           bool other) {
    const char* const stamped[]{"each bar's own close", "the close in front of each bar", "each bar's opening"};
    const auto name = std::string(file.hours) + " stamped at " + stamped[static_cast<int>(file.stamped)] + ", chart "
        + chart.timeframe + ", requests " + (other ? "of another symbol" : "made while the script runs");
    Script script(file, asked, other);
    bool taken = true;
    if (other) {
        const std::string symbol = "TEST:OTHER";
        taken = script.set_symbol_facts(symbol, "timezone", "UTC")
            && script.set_symbol_facts(symbol, "session", file.hours)
            && script.set_symbol_facts(symbol, "type", file.type)
            && script.set_symbol_feed(symbol, "60", finer.hours.data(), finer.hour_ends.data(), count(finer.hours))
            && script.set_symbol_feed(symbol, "1D", finer.days.data(), finer.day_ends.data(), count(finer.days));
    } else {
        taken = script.set_aux_security_feed(finer.rows.data(), count(finer.rows), "30");
    }
    if (taken) script.run(chart.bars.data(), count(chart.bars), chart.timeframe, chart.timeframe);
    if (!taken || !script.last_error().empty() || script.reads.size() != chart.bars.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.bars.size() << " chart bars and no error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i)
        for (std::size_t bar = 1; bar < chart.bars.size(); ++bar) {
            const auto want = expected(file, asked[i], chart.ends[bar]), got = rows_of(script.reads[bar].shown[i]);
            if (want == got) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << asked[i] << "\" on bar " << bar + 1 << ": expected the rows "
                      << want << ", got " << got << '\n';
            break;
        }
    for (std::size_t bar = 0; bar < chart.bars.size(); ++bar) {
        const auto& read = script.reads[bar];
        const Stamp stamp = chart.bars[bar].timestamp, closes = at(date_of(chart.ends[bar]), file.closes);
        if (read.time == stamp && read.closes == closes) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] on bar " << bar + 1 << ": expected time " << stamp << " and time_close "
                  << closes << ", got " << read.time << " and " << read.closes << '\n';
        break;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const File& file : files) {
        constexpr int quarter = 65;  // 13 weeks
        const auto finer = beside(file, quarter);
        for (const std::string timeframe : {"1D", "1W", "1M"}) {
            const auto chart = chart_of(file, timeframe, quarter);
            std::vector<std::string> shorter{"60", "240"};
            if (timeframe != "1D") shorter.push_back("D");
            ok &= check(file, chart, finer, shorter, false);
            ok &= check(file, chart, finer, {"60", "D"}, true);
        }
    }
    return ok ? 0 : 1;
}
