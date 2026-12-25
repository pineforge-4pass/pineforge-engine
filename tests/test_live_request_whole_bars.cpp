#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A live script with calc_on_every_tick = true can ask for a request at a trade in the middle of a
// chart bar. Or it passes whole chart bars over and asks again with the first trade of a later one.
// Either way it reads the requested bars that are over by then: each one once, in its turn and with
// all of its rows, never a price from the middle of the bar. A bar whose last row never came is over
// with its chart bar, too. The prices are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000, start = 1'893'456'000'000;  // midnight, in UTC
constexpr double none = std::numeric_limits<double>::quiet_NaN();
// Rows of 15 minutes on a chart of 60 minutes. Row k trades at k + 0.5 first and closes at k. The run
// knows the first two chart bars when it begins.
constexpr int rows = 28, known = 8;
// Two rows never come. Each is the last one of its chart bar, the first one also that of its 120 minutes.
constexpr bool never_came(int row) { return row == 16 || row == 20; }

struct Ask {
    const char* timeframe;
    bool array;
};
constexpr Ask requests[]{{"60", true}, {"30", true}, {"60", false}, {"120", false}};

// What the end of each chart bar leaves: the close of the requested bar before the last one, as close[1]
// has it in the request's expression, then the closes that the request shows.
constexpr const char* leaves[][std::size(requests)] = {
    {"- | 4", "2 | 2 4", "- | 4", "- |"},
    {"4 | 8", "6 | 6 8", "4 | 8", "- | 8"},
    {"8 | 12", "10 | 10 12", "8 | 12", "- | 8"},
    {"12 | 15", "14 | 14 15", "12 | 15", "8 | 15"},
    {"15 | 19", "18 | 18 19", "15 | 19", "8 | 15"},
    {"19 | 24", "22 | 22 24", "19 | 24", "15 | 24"},
    {"24 | 28", "26 | 26 28", "24 | 28", "15 | 24"},
};

std::string text(double value) {
    if (std::isnan(value)) return "-";
    const int whole = static_cast<int>(value);
    return std::to_string(whole) + (value == whole ? "" : ".5");
}

// What a generated script keeps for a request that is made while the script runs.
struct Request final : RuntimeContextEvaluator {
    const bool array;
    source::PineRuntimeSecurityCursor cursor;
    std::vector<double> shown;
    std::int64_t opening = std::numeric_limits<std::int64_t>::min();
    double last = none, before = none;

    Request(bool of_array, source::PineRuntimeSecurityCursor made) : array(of_array), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) {
            if (bar.timestamp != opening) before = last;
            opening = bar.timestamp;
            last = bar.close;
            if (!array) shown.clear();
            shown.push_back(bar.close);
        }, [&] { if (array) shown.clear(); });
    }
    std::string read() const {
        std::string out = text(before) + " |";
        for (const double close : shown) out += ' ' + text(close);
        return out;
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

enum class Asks { EveryTime, AtFirstTrades, BeforeTheEnd };

struct Script final : source::PineStrategyHost {
    const Asks asks;
    // By the chart bar that was over last: its closing calculation reads it, or the first trade behind it.
    std::map<int, std::vector<std::string>> reads;

    explicit Script(Asks when) : asks(when) {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_mintick(0.5);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        runtime_contexts().enable_history();
    }

    void on_source_bar(const Bar&) override {
        const bool opens = is_first_tick(), closes = is_last_tick();
        if ((asks == Asks::AtFirstTrades && !opens) || (asks == Asks::BeforeTheEnd && closes)) return;
        auto& service = runtime_contexts();
        std::vector<std::string> read;
        for (const Ask& ask : requests) {
            const auto handle = service.get_or_create({read.size() + 1, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Request>(
                    ask.array, make_runtime_security_cursor(ask.timeframe, false, false, ask.array));
            });
            service.advance(handle, runtime_security_frontier());
            read.push_back(dynamic_cast<const Request&>(service.published(handle)).read());
        }
        if (closes) reads[pine_bar_index()] = read;
        else if (opens && asks != Asks::EveryTime) reads[pine_bar_index() - 1] = read;
    }
};
}  // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t size) {
    return pineforge::checked_settings::boundary(error, size, [&] {
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":true,\"currency\":\"currency.NONE\"},"
            "\"unresolved\":[]}", json, capacity, required);
    });
}

namespace {
bool play(Script& script) {
    const auto opening = [](int row) { return start + (row - 1) * 15 * minute; };
    std::vector<Bar> bars;
    for (int row = 1; row <= known; ++row) {
        const double price = row;
        bars.push_back({price, price, price, price, 1, opening(row)});
    }
    // A mark before the first trade says that this feed sends marks.
    bool ok = script.stream_begin(bars.data(), known, "15", "60")
        && script.stream_push_calculation(known, opening(known + 1));
    std::uint64_t number = 0;
    for (int row = known + 1; ok && row <= rows; ++row) {
        if (never_came(row)) continue;
        auto time = opening(row);
        for (const double price : {row + 0.5, 1.0 * row}) {
            time += 1000;
            ok = ok && script.stream_push_tick({time, ++number, price, 1})
                && script.stream_push_calculation(price, time);
        }
        // Behind a missing row the next trade ends the chart bar, otherwise the clock does.
        ok = ok && script.stream_advance_time(opening(row + 1));
    }
    return ok && script.stream_end(false) && script.last_error().empty();
}

// The script reads what each chart bar from `first` to `last` has left.
bool check(const std::string& name, Asks asks, int first, int last) {
    Script script(asks);
    const bool played = play(script);
    const auto count = static_cast<std::size_t>(last - first + 1);
    if (!played || script.reads.size() != count || script.reads.begin()->first != first) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run without an error that reads " << count
                  << " chart bars from " << first << " on, got " << script.reads.size() << " and '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const auto& read : script.reads)
        for (std::size_t i = 0; i < std::size(requests); ++i) {
            const std::string want = leaves[read.first][i];
            if (read.second[i] == want) continue;
            std::cerr << "FAIL [" << name << "] " << requests[i].timeframe << (requests[i].array ? ", array" : "")
                      << ", chart bar " << read.first << ": expected '" << want << "', got '" << read.second[i]
                      << "'\n";
            ok = false;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = check("asks at every trade and at the end", Asks::EveryTime, 0, 6);
    // Nothing trades behind the last chart bar, so a script that waits for a trade doesn't read that one.
    // Over history every calculation is at a chart bar's end, so the last script begins with the live bars.
    ok &= check("asks with the first trade of a chart bar", Asks::AtFirstTrades, 0, 5);
    ok &= check("asks at every trade, but not at the end", Asks::BeforeTheEnd, 1, 5);
    return ok ? 0 : 1;
}
