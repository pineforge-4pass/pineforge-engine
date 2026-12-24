// A program through the C table that asks for nothing lets its quiet bars go by together, and so does
// one that only sends an order at each bar. Each runs once more with a hook at its inputs, where all
// bars go the ordinary way: it is handed the same decisions, byte for byte, and leaves the same run
// behind. The days it is told are the calendar's own answers.
//
// A program that doesn't say what the run keeps of its events keeps them all. Its bars go by as
// well, and the log has the same row for each price as on the ordinary way.
//
// Red where the decision of a call is filled by a question to the run: that ends the stretch at
// every bar. The runs that trade on the close are red where a bar with a round there goes whole,
// and those that keep all where only a run with a window lets bars go by.
//
// Source-free: this TU runs in the kernel-only profile.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"
#include <pineforge/native_c_api.h>
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    // Neither of the two is a question to the run.
    static const NativeExecutionConsumer& run_of(const BacktestEngine& engine) {
        return NativeExecutionConsumer::slot(engine);
    }
    // Does the bar go by together with others, also with an order in its call?
    static bool goes_by(const NativeExecutionConsumer& run) {
        return run.watch_ != NativeExecutionConsumer::Watch::None;
    }
};
}  // inline namespace engine_script_run_v23
}  // namespace pineforge

namespace {
using namespace r4_test;
using Probe = NativeExecutionConsumerProbe;

constexpr std::int64_t kMinute = 60000, kDay = 1440 * kMinute;

struct Hours {
    const char* name;
    const char* timeframe;
    const char* session;
    const char* timezone;
    std::int64_t length;
};

struct Program {
    const native_calendar::SessionCalendar* calendar = nullptr;
    bool sends = false;
    pf_strategy_t host = nullptr;
    std::string told; // each decision and its bar as they lie in memory
    std::uint64_t order = 0;
    int bars = 0, together = 0, other_days = 0, refused = 0;

    static int on_input(void*, const pf_bar_t*, std::int32_t, std::int32_t) { return 0; }
    static int on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
        auto& self = *static_cast<Program*>(user);
        self.take(*bar, *at);
        return 0;
    }
    void take(const pf_bar_t& bar, const pf_native_decision_v1& at) {
        told.append(reinterpret_cast<const char*>(&bar), sizeof bar);
        told.append(reinterpret_cast<const char*>(&at), sizeof at);
        const auto day = [this](std::int64_t ms) { return native_calendar::session_day_ordinal(*calendar, ms); };
        other_days += !at.has_session_day || !at.has_next_input_session_day
            || day(at.script_interval_open_ms) != at.session_day_ordinal
            || day(at.script_interval_next_input_open_ms) != at.next_input_session_day_ordinal;
        if (sends) send();
        const auto& run = Probe::run_of(*static_cast<BacktestEngine*>(host));
        together += Probe::goes_by(run);
        ++bars;
    }
    // One order far below the market, sent anew at every bar.
    void send() {
        pf_native_request_v1 request;
        std::memset(&request, 0, sizeof request);
        request.struct_size = static_cast<std::uint32_t>(sizeof request);
        request.version = PF_NATIVE_API_VERSION;
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 1;
        request.trigger = PF_NATIVE_TRIGGER_LIMIT;
        request.p1 = 1 + .01 * (bars % 8);
        request.label = "far";
        std::uint64_t next = 0;
        const int answer = order ? strategy_native_replace_v1(host, order, &request, &next)
                                 : strategy_native_submit_v1(host, &request, &next, nullptr);
        if (answer == PF_NATIVE_OK) order = next;
        else ++refused;
    }
};

struct Left {
    Program program;
    std::string report, events;
    std::uint64_t digest = 0;
    int prices = 0; // rows of the log that are a price
};

template<class T>
void append(std::string& bytes, const T& value) {
    bytes.append(reinterpret_cast<const char*>(&value), sizeof value);
}

// Every event that the run has kept, page by page.
void read_events(Left& out) {
    std::vector<pf_native_event_v1> page(1024);
    for (std::uint64_t after = 0;;) {
        const int rows = strategy_native_events_v1(out.program.host, after, page.data(), static_cast<int>(page.size()));
        REQUIRE(rows >= 0);
        if (!rows) return;
        for (int i = 0; i < rows; ++i) {
            const auto& row = page[static_cast<std::size_t>(i)];
            // Up to there every byte is one of a member.
            out.events.append(reinterpret_cast<const char*>(&row), offsetof(pf_native_event_v1, reserved0));
            out.prices += row.kind == PF_NATIVE_EVENT_DRIVER_POINT;
            after = row.ordinal;
        }
    }
}

struct Kind {
    const char* name;
    bool sends;
    bool on_close; // its orders have a round of their own behind each calculation
    bool keeps;    // it says nothing of its events, so the run keeps them all
};

Left run(const Hours& hours, const native_calendar::SessionCalendar& calendar, const std::vector<Bar>& bars,
         const Kind& kind, bool ordinary) {
    static_assert(sizeof(pf_bar_t) == sizeof(Bar));
    Left out;
    auto& program = out.program;
    program.calendar = &calendar;
    program.sends = kind.sends;

    pf_native_callbacks_v1 table;
    std::memset(&table, 0, sizeof table);
    table.struct_size = static_cast<std::uint32_t>(sizeof table);
    table.version = PF_NATIVE_API_VERSION;
    table.user = &program;
    table.on_bar = &Program::on_bar;
    if (ordinary) table.on_input = &Program::on_input;
    program.host = strategy_native_host_create_v1(&table);
    REQUIRE(program.host != nullptr);

    pf_native_run_spec_v1 spec;
    std::memset(&spec, 0, sizeof spec);
    spec.struct_size = static_cast<std::uint32_t>(sizeof spec);
    spec.session_key = "c-stretch";
    spec.run_number = 1;
    spec.input_tf = spec.script_tf = hours.timeframe;
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "stock";
    spec.currency = spec.basecurrency = "USD";
    spec.description = spec.volumetype = spec.chart_timezone = "";
    spec.timezone = hours.timezone;
    spec.session = hours.session;
    spec.initial_capital = 100000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = .01;
    spec.fee_kind = PF_NATIVE_FEE_PERCENT;
    spec.fee_value = .05;
    spec.close_execution = kind.on_close ? PF_NATIVE_CLOSE_EXECUTION_AFTER_CALCULATION
                                         : PF_NATIVE_CLOSE_EXECUTION_NEXT_ELIGIBLE_POINT;
    spec.allowed_open_directions = PF_NATIVE_OPEN_DIRECTIONS_BOTH;
    pf_native_run_spec_ext_v1 more;
    std::memset(&more, 0, sizeof more);
    more.struct_size = static_cast<std::uint32_t>(sizeof more);
    more.version = PF_NATIVE_API_VERSION;
    more.present_mask = PF_NATIVE_SPEC_EXT_REPORT;
    more.report_policy = PF_NATIVE_REPORT_KERNEL_RECORDED;
    if (!kind.keeps) {
        more.present_mask |= PF_NATIVE_SPEC_EXT_EVENT_RETENTION;
        more.event_retention = PF_NATIVE_EVENT_RETENTION_WINDOW;
    }
    REQUIRE(strategy_configure_native_ext_v1(program.host, &spec, &more) == PF_NATIVE_OK);
    REQUIRE(strategy_native_run_v1(program.host, reinterpret_cast<const pf_bar_t*>(bars.data()),
                                   static_cast<int>(bars.size()), nullptr) == PF_NATIVE_OK);

    pf_report_t report;
    std::memset(&report, 0, sizeof report);
    REQUIRE(strategy_stream_fill_report(program.host, &report) == 0);
    append(out.report, report.total_trades);
    append(out.report, report.net_profit);
    append(out.report, report.input_bars_processed);
    append(out.report, report.script_bars_processed);
    append(out.report, report.equity_curve_len);
    for (std::int64_t i = 0; i < report.equity_curve_len; ++i) {
        append(out.report, report.equity_curve[i].time_ms);
        append(out.report, report.equity_curve[i].equity);
        append(out.report, report.equity_curve[i].open_profit);
    }
    CHECK(report.equity_curve_len == static_cast<std::int64_t>(bars.size()));
    strategy_native_report_free_v1(&report);
    out.digest = strategy_broker_state_hash(program.host);
    read_events(out);
    strategy_native_host_free(program.host);
    program.host = nullptr;
    return out;
}

std::vector<Bar> tape(const Hours& hours, const native_calendar::SessionCalendar& calendar) {
    std::mt19937 random(7);
    const auto step = [&random] { return .01 * (static_cast<int>(random() % 41) - 20); };
    std::vector<Bar> bars;
    double price = 100;
    // From a Thursday on: two weekends, and one of them moves the clocks of New York.
    const std::int64_t first = native_calendar::native_civil_days(2024, 3, 7) * kDay;
    for (std::int64_t at = first; at < first + 12 * kDay; at += hours.length) {
        if (!native_calendar::in_session(calendar, at)) continue;
        const double open = price + step(), close = open + step();
        bars.push_back({open, std::max(open, close) + .05, std::min(open, close) - .05, close, 10, at});
        price = close;
    }
    return bars;
}

void check(const Hours& hours) {
    const auto calendar = native_calendar::parse_session(hours.session, hours.timezone);
    REQUIRE(calendar.has_value());
    const auto bars = tape(hours, *calendar);
    REQUIRE(bars.size() > 200);
    // An order can trade on the close of its bar, so there one at each bar would part them all.
    for (const Kind& kind : {Kind{"reads", false, false, false}, Kind{"sends", true, false, false},
                             Kind{"trades on the close", false, true, false},
                             Kind{"reads, keeps all", false, false, true},
                             Kind{"sends, keeps all", true, false, true}}) {
        const std::string name = std::string(hours.name) + ", " + kind.name;
        scenario = name.c_str();
        const Left as_it_is = run(hours, *calendar, bars, kind, false);
        const Left ordinary = run(hours, *calendar, bars, kind, true);
        for (const Left* one : {&as_it_is, &ordinary}) {
            CHECK(one->program.bars == static_cast<int>(bars.size()));
            CHECK(one->program.refused == 0);
            CHECK(one->program.other_days == 0);
            CHECK(one->prices == (kind.keeps ? 4 * static_cast<int>(bars.size()) : 0));
        }
        CHECK(as_it_is.program.told == ordinary.program.told);
        CHECK(as_it_is.report == ordinary.report);
        CHECK(as_it_is.digest == ordinary.digest);
        CHECK(as_it_is.events == ordinary.events);
        // The first and the last bar of each part of a day go the ordinary way.
        CHECK(as_it_is.program.together * 10 >= as_it_is.program.bars * 8);
        CHECK(ordinary.program.together == 0);
        std::printf("%-28s %6d bars, %6d together\n", scenario, as_it_is.program.bars, as_it_is.program.together);
        scenario = "setup";
    }
}
}  // namespace

int main() {
    const Hours all[] = {
        {"around the clock", "1", "24x7", "UTC", kMinute},
        {"New York", "1", "0930-1600", "America/New_York", kMinute},
        {"with a break", "5", "0900-1130,1230-1600", "Asia/Tokyo", 5 * kMinute},
        {"a night", "15", "1800-1700", "America/New_York", 15 * kMinute},
    };
    for (const Hours& hours : all) {
        try {
            check(hours);
        } catch (const Stop&) {
        }
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
