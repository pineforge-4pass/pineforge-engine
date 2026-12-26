// SPDX-License-Identifier: Apache-2.0
// The memory number that a run says of itself before it starts, against the most that it has on the heap. The number
// also counts windows that few runs open, so against all of it a store that nobody counts would not show. Here each
// run is held against its own part of the number: a script, a program, a live run of both and what a program can ask
// for against their work space, and a program with many lots against what the number has for the rows of a lot. A
// store of 128 KiB that the number doesn't know stands out there, and so does a part that the number has lost.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include "../src/memory_plan.hpp"
#include "../src/native_execution_consumer.hpp"
#include "../src/report_scratch.hpp"
#include "../src/setting_edits.hpp"
#include "../src/trading_day.hpp"

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/store_memory.hpp>
#include <pineforge/memory_plan.h>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace heap = global_allocation;
namespace no = native_order;
using detail::LiveMemory;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::uint64_t kReportBlocks = 5 * report_sink::kScratchBlockBytes; // as the number counts them
constexpr std::uint64_t kSmallestLoss = 128 * 1024;
// The journal's store counts 64 KiB for a frame: its 32 events, and what these can have beside them. Each of these runs
// has one frame, and its few events have nothing there. So the heap holds so much less than the stores count.
constexpr std::uint64_t kEmptyInFrame =
    detail::StoreMemory::journal_frame - 32 * sizeof(std::optional<no::CommandEvent>);

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

std::vector<Bar> tape(std::size_t count) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < count; ++i)
        bars.push_back({100, 101, 99, 100, 1, 1704067200000LL + static_cast<std::int64_t>(i) * 60000});
    return bars;
}

NativeRunSpec program(std::uint64_t orders, std::uint64_t lots) {
    NativeRunSpec spec;
    spec.identity = {"program", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:PLAN";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1e9;
    spec.point_value = spec.account_fx = spec.price_tick = 1;
    spec.max_unfilled_orders = orders;
    spec.max_open_lots = lots;
    return spec;
}

// The number of the run's calculations, and what its stores count for themselves.
struct Seen {
    int bars = 0;
    std::shared_ptr<detail::StoreMemory> stores;
    int calculation() {
        stores = detail::StoreMemory::current();
        return bars++;
    }
};

// What a program can ask for beside its orders.
struct Wishes {
    bool recorded = false; // that the kernel records its report
    bool marks = false;    // and marks the lots that are open at the end
    std::string replay;    // a replay file
    std::size_t letters = 0; // a trace, of as many names as a run finds in memory, with so many letters each
    bool all_day = false;    // hours of one window
};
constexpr char six_windows[] = "0000-0200,0210-0400,0410-0600,0610-0800,0810-1000,1010-1200", all_day[] = "24x7";
// One lot, and one order that waits for a price that never comes.
struct Program final : NativeStrategyHost {
    Seen seen;
    const std::size_t letters;
    explicit Program(const Wishes& wishes = Wishes()) : letters(wishes.letters) {
        auto spec = program(2, 1);
        // As many windows as a usual text has, in a zone with a list of clock changes. So the run fills one of the
        // two memories of trading days that the number has for it.
        if (!wishes.all_day) {
            spec.timezone = "Europe/London";
            spec.session = six_windows;
        }
        set_trace_enabled(letters != 0);
        if (wishes.recorded) spec.report_policy = NativeReportPolicy::KernelRecorded;
        spec.report_open_position_at_end = wishes.marks;
        // A summary folds the points, and a replay file needs each of them.
        require(!wishes.recorded || !wishes.replay.empty()
                    || set_report_mode_v1(ReportMode::SUMMARY_ONLY) == PF_REPORT_MODE_ACCEPTED,
                "NOT COMPARED: the summary is refused");
        require(wishes.replay.empty() || !set_report_replay_v1(wishes.replay.c_str(), "memory"),
                "NOT COMPARED: the replay file is refused");
        require(configure_native(spec).status == NativeSetupStatus::Applied, "NOT COMPARED: the setup is refused");
    }
    void before(const std::vector<Bar>&, std::size_t) {}
    void between_live_bars() {}
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const int now = seen.calculation();
        no::Request out{no::Reduce{no::ExplicitUnits{1}}, "out", ""};
        out.trigger = no::Limit{1000};
        if (now == 0) require(submit({no::Transact{10}, "in", ""}).handle.has_value(), "NOT COMPARED: no entry");
        if (now == 1) require(submit(out).handle.has_value(), "NOT COMPARED: no exit");
        const auto names = NativeExecutionConsumer::traced_names(CacheDefaults().name_cache_bytes);
        for (std::size_t i = 0; now == 0 && letters && i < names; ++i) {
            const auto number = std::to_string(i);
            trace(std::string(letters - number.size(), 'n') + number, 0.0);
        }
    }
};
// The same, but half of the lot goes at the fourth bar. In a live run that is behind the marks of the bar before, and
// settings come while it works: more than wait in memory for its end, so the others go to a file. Over history the
// script also has the bars of another symbol, which no live run can have.
struct Script final : source::PineStrategyHost {
    Seen seen;
    Script() {
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
    }
    void before(const std::vector<Bar>& bars, std::size_t live) {
        if (live) return;
        std::vector<std::int64_t> ends;
        for (const auto& bar : bars) ends.push_back(bar.timestamp + 60000);
        require(set_symbol_feed("TEST:OTHER", "1", bars.data(), ends.data(), static_cast<int>(bars.size())),
                "NOT COMPARED: the bars of the other symbol are refused");
    }
    void between_live_bars() {
        set_trade_start_time(0);
        require(add_session_holiday(20300101), "NOT COMPARED: the setting is refused");
        for (int i = 0; seen.bars == 3 && i < 700; ++i) set_input("input " + std::to_string(i), "1");
    }
    void on_source_bar(const Bar&) override {
        const int now = seen.calculation();
        if (now == 0) strategy_entry("in", true, none, none, 10);
        if (now == 1) strategy_exit("out", "in", 1000, none);
        if (now == 2) strategy_close("in", "", 5);
    }
};

// Opens one lot on each bar. When a power of two of them is open, one close names them all and another one goes by
// their cohort. With the next lot each list of lots has just doubled, and nowhere else does a lot take more room.
struct Lots final : NativeStrategyHost {
    static constexpr int most = 4096;
    int bar = 0;
    std::size_t limit = 0, in_file = 0;
    std::vector<no::RequestHandle> openings;
    no::CohortHandle cohort;

    Lots() {
        require(configure_native(program(3, most + 1)).status == NativeSetupStatus::Applied,
                "NOT COMPARED: the setup is refused");
    }
    void send(no::Request request) {
        const auto sent = submit(request);
        require(sent.handle.has_value(), "NOT COMPARED: an order is refused");
        if (!std::holds_alternative<no::Transact>(request.intent)) return;
        openings.push_back(*sent.handle);
        cohort_add(cohort, *sent.handle);
    }
    void waits(no::OrderIntent intent, no::Owner owner) {
        no::Request close{std::move(intent), "out", ""};
        close.trigger = no::Limit{1000};
        close.owner = std::move(owner);
        send(std::move(close));
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto* living = LiveMemory::current();
        require(living != nullptr, "NOT COMPARED: the program runs outside the run's memory");
        limit = living->limit();
        in_file = std::max(in_file, living->mapped());
        if (!bar) cohort = cohort_open();
        if (bar == most) {
            waits(no::Flatten{}, no::BindOpenings{openings, position_cycle_seq(), {}});
            waits(no::HostSized{no::HostSizedKind::Close, std::nullopt}, no::BindCohort{cohort});
        }
        if (bar <= most) send({no::Transact{1}, "in", ""});
        if (bar == most + 1) {
            require(physical_position().lot_count == static_cast<std::size_t>(most) + 1,
                    "NOT COMPARED: " + std::to_string(physical_position().lot_count) + " lots are open");
            send({no::Flatten{}, "all", ""});
        }
        ++bar;
    }
};

// The number, read with the smallest total for the stores, which the run gets as well. So they keep next to nothing.
// `whole`: the total is what they take by themselves.
pf_memory_plan_v1 planned(BacktestEngine& host, std::size_t bars, bool whole = false) {
    pf_memory_plan_input_v1 input{};
    input.struct_size = sizeof input;
    input.version = 1;
    input.chart_bars = static_cast<std::int64_t>(bars);
    input.input_tf = input.script_tf = "1";
    pf_memory_plan_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    require(strategy_memory_plan_v1(&host, &input, &plan) == 0, "NOT COMPARED: no number for the run");
    const pf_cache_policy_entry_v1 total{PF_CACHE_KIND_TOTAL_MEMORY, 0,
                                         whole ? plan.store_bytes : plan.store_minimum_bytes};
    const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &total, {}};
    require(strategy_set_cache_policy_v1(&host, &policy) == 0, "NOT COMPARED: the total is refused");
    return plan;
}

// The work space of the run itself. Beside it the number has windows for calendars, session times and long texts and a
// second memory of trading days, which none of these runs opens. `shut`: the others that this run leaves shut.
std::uint64_t own_space(const pf_memory_plan_v1& plan, std::uint64_t shut) {
    using Text = CacheDefaults::TextWindows;
    shut += CacheDefaults::calendar_text_bytes + CacheDefaults::calendar_context_bytes
        + CacheDefaults::calendar_argument_bytes + detail::session_argument_bytes()
        + 2 * Text::chunk_bytes + Text::time_work_bytes + native_calendar::day_memory_bytes(64);
    return plan.fixed_bytes - std::min<std::uint64_t>(plan.fixed_bytes, shut);
}
// The list of all trading days keeps the days of several symbols, and a run with these hours opens so many of them.
std::uint64_t shut_days(const std::string& session, std::size_t open) {
    return (internal::most_kept_symbols - open) * internal::kept_days_bytes(session.size());
}

// Runs, with so many of the bars live, and answers with the most that lay on the heap beside the stores. It goes on
// recording, for a report behind the run.
template<class Host>
std::uint64_t most_held(Host& host, const std::vector<Bar>& bars, std::size_t live) {
    heap::live_bytes = heap::peak_bytes = 0;
    heap::recording = true;
    const auto before = bars.size() - live;
    bool fed = true;
    if (!live) {
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    } else {
        fed = host.stream_begin(bars.data(), static_cast<int>(before), "1", "1");
        for (auto i = before; fed && i < bars.size(); ++i) {
            fed = host.stream_push_bar(bars[i]);
            host.between_live_bars();
        }
        fed = fed && host.stream_end();
    }
    const std::size_t most = heap::peak_bytes + kEmptyInFrame;
    require(fed && !host.last_run_status() && host.seen.stores && host.seen.bars == static_cast<int>(bars.size()),
            "NOT COMPARED: the run ends early: " + host.last_error());
    return most - std::min(most, host.seen.stores->peak());
}

// `loss`: the part whose loss has to show. With more room than that the row would hold nothing.
bool held(const std::string& name, std::uint64_t own, std::uint64_t used, std::uint64_t loss = kSmallestLoss) {
    std::cout << name << ": " << used << " bytes, its part of the number " << own << '\n';
    if (used <= own && own - used < loss) return true;
    std::cerr << "FAIL " << name << ": " << used << " bytes beside the stores, and the number has " << own
              << " for them" << (used > own ? "" : ", so much that a lost part of it would not show") << '\n';
    return false;
}

template<class Host>
bool small(const std::string& name, std::size_t live, std::uint64_t shut) {
    const auto bars = tape(6);
    Host host;
    host.before(bars, live);
    const auto plan = planned(host, bars.size() - live);
    const auto used = most_held(host, bars, live);
    heap::recording = false;
    return held(name, own_space(plan, shut), used);
}

// A program with what it asks for. A run that the kernel records keeps its last point for a digest, too. The number
// counts that with the orders, so here it is left out: it is what such a run has more without any other wish.
bool wished(const std::string& name, const Wishes& more) {
    const auto bars = tape(6);
    const auto run = [&](const Wishes& wishes) {
        Program host(wishes);
        const auto plan = planned(host, bars.size());
        const auto used = most_held(host, bars, 0);
        heap::recording = false;
        const auto shut = kReportBlocks + shut_days(six_windows, 0);
        return std::pair<std::uint64_t, std::uint64_t>(own_space(plan, shut), used);
    };
    Wishes recorded;
    recorded.recorded = true;
    const auto plain = run(Wishes()), kept = run(recorded), all = run(more);
    return held(name, all.first, plain.second + all.second - std::min(all.second, kept.second),
                all.first - plain.first);
}

// A run finds the names of a trace in memory, as many as the bytes for names allow. With one letter more than such a
// name has they lie in the files alone, and nothing else changes.
bool with_a_trace() {
    const auto bars = tape(6);
    const auto run = [&](std::size_t letters) {
        Wishes wishes;
        wishes.letters = letters;
        Program host(wishes);
        const auto plan = planned(host, bars.size(), true);
        (void)most_held(host, bars, 0);
        heap::recording = false;
        return std::pair<std::uint64_t, std::uint64_t>(plan.fixed_bytes, heap::peak_bytes);
    };
    constexpr std::size_t longest = NativeExecutionConsumer::traced_name_chars;
    const auto plain = run(0), longer = run(longest + 1), found = run(longest);
    const auto own = found.first - plain.first;
    return held("the names of a trace", own, found.second - std::min(found.second, longer.second), own);
}

// A place for the replay file.
struct Folder {
    std::string name = "memory-plan-XXXXXX", file;
    Folder() {
        require(::mkdtemp(name.data()) != nullptr, "NOT COMPARED: no folder for the replay file");
        file = name + "/replay";
    }
    ~Folder() {
        ::unlink(file.c_str());
        ::rmdir(name.c_str());
    }
};

// The points of the report lie on disk, and a summary folds them block by block. The last point that the run keeps for
// a digest is here, too, although the number counts it with the orders.
bool with_its_report() {
    const auto bars = tape(10000);
    Wishes wishes;
    wishes.recorded = wishes.all_day = true;
    Program host(wishes);
    const auto plan = planned(host, bars.size());
    const auto used = most_held(host, bars, 0);
    const auto left = heap::live_bytes;
    heap::peak_bytes = left;
    ReportC report{};
    host.fill_report(&report);
    heap::recording = false;
    const auto blocks = heap::peak_bytes - left;
    BacktestEngine::free_report(&report);
    std::cout << "the run " << used << ", the report " << blocks << '\n';
    require(blocks >= report_sink::kScratchWindowBytes, "NOT COMPARED: the report opens no block");
    const auto own = own_space(plan, shut_days(all_day, 0));
    return held("a program of 10,000 bars and its report", own, used + blocks, kReportBlocks);
}

std::size_t asked = 0; // the most that the counted tables have held, with the block that is just being made
void look(std::size_t size) {
    if (const auto* run = LiveMemory::current()) asked = std::max(asked, run->held() + size);
}

// With the smallest total the tables of a run have what the number counts for its orders and lots. What finds no room
// there goes to the run's work file.
bool many_lots() {
    const auto bars = tape(static_cast<std::size_t>(Lots::most) + 4);
    Lots host;
    host.openings.reserve(Lots::most + 1);
    (void)planned(host, bars.size());
    heap::on_recorded = look;
    heap::recording = true;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    heap::recording = false;
    heap::on_recorded = nullptr;
    require(!host.last_run_status() && host.bar == static_cast<int>(bars.size())
                && !host.physical_position().lot_count, "NOT COMPARED: the run ends early: " + host.last_error());
    const auto lots = static_cast<std::size_t>(Lots::most) + 1;
    std::cout << "a program with " << lots << " lots: its tables ask for " << asked << " bytes, " << asked / lots
              << " for each, the number has " << host.limit << ", " << host.limit / lots << " for each; in the file "
              << host.in_file << '\n';
    if (!host.in_file) return true;
    std::cerr << "FAIL a program with " << lots << " lots: the number has too little for their rows, "
              << host.in_file << " bytes lie in the work file\n";
    return false;
}
} // namespace

int main() try {
    // No compiled module says that these scripts make none of their session texts. Of the kept calendars and of the
    // three memories of trading days beside them, hours of one window fill next to nothing.
    const auto script = kReportBlocks + native_calendar::kept_calendar_bytes(64, true)
        + 2 * native_calendar::day_memory_bytes(64);
    // A script asks for its own days, for those that its hours alone would have and for those of early and late
    // trading. The live run is told the same and comes behind that one, so it goes on with the places that are open,
    // whatever settings come that say nothing of its days. A program asks for none.
    constexpr std::size_t over_history = 3, live = 0;
    // Over history a script marks its lots once, and no setting comes.
    const auto once = NativeExecutionConsumer::lot_marks_bytes() + SettingEdits::list_bytes()
        + SettingEdits::stream_bytes();
    const auto program = kReportBlocks + shut_days(six_windows, 0);
    bool ok = small<Script>("a script", 0, script + once + shut_days(all_day, over_history));
    ok &= small<Program>("a program", 0, program);
    ok &= small<Script>("a live run of a script", 4, script + shut_days(all_day, live));
    ok &= small<Program>("a live run of a program", 4, program);
    ok &= with_a_trace();
    Wishes marks, replay;
    marks.recorded = marks.marks = replay.recorded = true;
    ok &= wished("a program that marks its open lots", marks);
    const Folder folder;
    replay.replay = folder.file;
    ok &= wished("a program with a replay file", replay);
    ok &= with_its_report();
    ok &= many_lots();
    return ok ? 0 : 1;
} catch (const std::exception& error) {
    heap::recording = false;
    std::cerr << error.what() << '\n';
    return 1;
}
