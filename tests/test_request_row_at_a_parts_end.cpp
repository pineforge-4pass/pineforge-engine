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

// Behind a comma the hours begin a new grid of bars, so the last bar in front of it can be short. A row
// stamped exactly where a part of the hours ends is the print there, and "a batch lays it into the chart's
// bar that holds this time" (docs/pages/native-engine.md). The requests read it with that chart bar: one of
// the chart's own timeframe "gives the chart's own bars" (docs/pages/mtf.md), and any other one that ends
// with the part is over with it and shows there, as on a day without such a row. They read the same whether
// they are known before the run or made during it. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp at(int date, int minutes) {
    return (native_calendar::native_civil_days(2030, 1, date) * 1440 + minutes) * 60'000;
}

struct Part {
    int opens, closes;  // in minutes of the date
};
constexpr char hours[] = "0930-1200,1300-1530";
constexpr Part parts[]{{570, 720}, {780, 930}};
constexpr int dates[]{7, 8};  // a Monday and a Tuesday
constexpr int row = 15, chart = 60;
constexpr const char* timeframes[]{"60", "45", "90", "120", "240"};

struct Shown {
    Stamp time = 0;
    double close = 0, volume = 0;
};
bool same(const Shown& one, const Shown& other) {
    return one.time == other.time && one.close == other.close && one.volume == other.volume;
}
std::ostream& operator<<(std::ostream& out, const Shown& shown) {
    return out << shown.time << '/' << shown.close << '/' << shown.volume;
}

// Each row closes at its number. With `prints` one more is stamped where each part ends.
std::vector<Bar> rows_of(bool prints) {
    std::vector<Bar> rows;
    for (const int date : dates)
        for (const auto& part : parts)
            for (int time = part.opens; time < part.closes || (prints && time == part.closes); time += row) {
                const auto price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, 1, at(date, time)});
            }
    return rows;
}

// The last bar of `width` minutes that is over with each chart bar.
std::vector<Shown> expected(const std::vector<Bar>& rows, int width) {
    std::vector<Shown> all;
    Shown last;
    for (const int date : dates)
        for (const auto& part : parts)
            for (int open = part.opens; open < part.closes; open += chart) {
                for (int from = part.opens; from < part.closes; from += width) {
                    const int until = std::min(from + width, part.closes);
                    if (until <= open || until > std::min(open + chart, part.closes)) continue;
                    last = {at(date, from), 0, 0};
                    for (const auto& bar : rows) {
                        const bool print = until == part.closes && bar.timestamp == at(date, until);
                        if (bar.timestamp < last.time || (bar.timestamp >= at(date, until) && !print)) continue;
                        last.close = bar.close;
                        ++last.volume;
                    }
                }
                all.push_back(last);
            }
    return all;
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Shown shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) {
                        if (complete) shown = {bar.timestamp, bar.close, bar.volume};
                    },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::vector<Shown>> reads;  // by chart bar

    explicit Script(bool made) : made_(made), now_(std::size(timeframes)) {
        if (made_) runtime_contexts().enable_history();
    }

private:
    const bool made_;
    std::vector<Shown> now_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !made_ && i < std::size(timeframes); ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = {bar.timestamp, bar.close, bar.volume};
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; made_ && i < std::size(timeframes); ++i) {
            const std::string timeframe = timeframes[i];
            const auto handle = service.get_or_create({i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        reads.push_back(now_);
    }
};

bool check(bool prints, bool made) {
    const auto rows = rows_of(prints);
    const std::string name = std::string(prints ? "a row at the end of each part" : "no such row")
        + (made ? ", made during the run" : ", known before it");
    Script script(made);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(hours);
    script.run(rows.data(), static_cast<int>(rows.size()), std::to_string(row), std::to_string(chart));
    bool ok = true;
    for (std::size_t i = 0; i < std::size(timeframes); ++i) {
        const auto want = expected(rows, std::stoi(timeframes[i]));
        if (script.last_run_status() || !script.last_error().empty() || script.reads.size() != want.size()) {
            std::cerr << "NOT COMPARED " << name << ": expected " << want.size() << " chart bars without an error, got "
                      << script.reads.size() << " and '" << script.last_error() << "'\n";
            return false;
        }
        for (std::size_t bar = 0; bar < want.size(); ++bar) {
            const auto& got = script.reads[bar][i];
            if (same(got, want[bar])) continue;
            std::cerr << "FAIL " << name << ", \"" << timeframes[i] << "\" on chart bar " << bar + 1 << " of "
                      << want.size() << ": expected time/close/volume " << want[bar] << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool prints : {false, true})
        for (const bool made : {false, true}) ok &= check(prints, made);
    return ok ? 0 : 1;
}
