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

// Of the requested bars that close in a chart bar a request with lookahead off reads the last one (docs/pages/mtf.md).
// Nothing need trade in the last hours of a day, and then its last rows are missing. The day is over all the same when
// the chart bar is, so the chart bar shows it, and not the day before. That holds on charts of several days, weeks and
// months, whether the run has a list of all its trading days or none, and wherever that list begins: inside a year it
// can't say how the days of that year are counted. The hours, the dates and the prices are made up: each row trades at
// its own number, so the last requested bar closes at the price of the chart bar itself.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp date_of(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
// New York's shares in its winter, five hours behind UTC.
constexpr Stamp local(Stamp date, int minutes) { return (date * 1440 + 300 + minutes) * minute; }
constexpr int opens = 570, closes = 960;
constexpr bool trades(Stamp date) { return ((date + 3) % 7 + 7) % 7 < 5; }

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double last = 0;
    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) last = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

const char* const asked[]{"D", "240"};

struct Script final : source::PineStrategyHost {
    struct Read {
        double close;
        std::array<double, 4> values;  // of the two requests, known before the run and made during it
    };
    std::vector<Read> reads;
    std::array<double, 2> known{};

    Script() {
        set_syminfo_type("stock");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("0930-1600:23456");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; i < 2; ++i) register_security_eval(i, std::string(asked[i]), input_tf_, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) known[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        Read read{bar.close, {known[0], known[1], 0, 0}};
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < 2; ++i) {
            const std::uint64_t place = i + 1;
            const auto handle = service.get_or_create({place, asked[i], service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(std::string(asked[i]), false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            read.values[2 + i] = dynamic_cast<Made&>(service.published(handle)).last;
        }
        reads.push_back(read);
    }
};

enum class List { none, inside_the_year, from_the_year_before };
const char* const lists[]{"no list", "a list that begins inside the year", "a list that begins in the year before"};

bool check(const char* chart, int width, int missing, List list) {
    // From a Monday in January to a Friday in March.
    const Stamp first = date_of(2030, 1, 14), last = date_of(2030, 3, 8);
    std::vector<Bar> rows;
    SessionDates days;
    for (Stamp date = list == List::from_the_year_before ? date_of(2029, 12, 3) : first; date <= last + 40; ++date) {
        if (!trades(date)) continue;
        days.emplace_back(local(date, opens), local(date, closes));
        if (date < first || date > last) continue;
        for (int time = opens; time < closes - missing * width; time += width) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, local(date, time)});
        }
    }
    const std::string name = std::string("[") + chart + " from " + std::to_string(width) + " minutes, "
        + std::to_string(missing) + " missing, " + lists[static_cast<int>(list)] + "] ";
    Script script;
    const bool taken = list == List::none || script.set_symbol_calendar(days);
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), std::to_string(width), chart);
    if (!taken || !script.last_error().empty() || script.reads.size() < 2) {
        std::cerr << "NOT COMPARED " << name << "expected chart bars without an error, got " << script.reads.size()
                  << ", '" << script.last_error() << "'\n";
        return false;
    }
    // The data can end inside the last chart bar.
    script.reads.pop_back();
    bool right = true;
    for (std::size_t i = 0; i < 4; ++i) {
        std::size_t wrong = 0, bar = 0;
        for (std::size_t at = 0; at < script.reads.size(); ++at)
            if (script.reads[at].values[i] != script.reads[at].close && !wrong++) bar = at;
        if (!wrong) continue;
        right = false;
        std::cerr << "FAIL " << name << '"' << asked[i % 2] << '"' << (i < 2 ? "" : ", made during the run") << ": "
                  << wrong << " of " << script.reads.size() << " chart bars, the first one is number " << bar + 1
                  << ": expected " << script.reads[bar].close << ", got " << script.reads[bar].values[i] << '\n';
    }
    return right;
}
}  // namespace

int main() {
    bool right = true;
    for (const char* const chart : {"2D", "3D", "1W", "2W", "1M"})
        for (const int width : {30, 60})
            for (const int missing : {0, 1, 3})
                for (const List list : {List::none, List::inside_the_year, List::from_the_year_before})
                    right = check(chart, width, missing, list) && right;
    return right ? 0 : 1;
}
