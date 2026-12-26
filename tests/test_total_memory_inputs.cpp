// SPDX-License-Identifier: Apache-2.0
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"
#include "../src/native_execution_consumer.hpp"
#include "../src/trading_day.hpp"
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pineforge.h>
#include "native_calc_timing_fixture.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
namespace heap = global_allocation;
using detail::Store;
constexpr std::size_t total = 1024 * 1024;
constexpr std::int64_t start = 1704067200000LL;
constexpr int bars = 5;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void aligned(const char* name, std::int64_t a, std::int64_t b, bool required = true) {
    if (a != b || a < 0 || (required && !a))
        throw std::runtime_error(std::string("NOT COMPARED ") + name + "="
            + std::to_string(a) + "/" + std::to_string(b));
}

struct Report {
    ReportC value{};
    ~Report() { BacktestEngine::free_report(&value); }
};

void compare(const ReportC& a, const ReportC& b) {
    const auto rows = [](const char* name, auto* x, auto* y, auto n, auto m, bool required) {
        aligned(name, n, m, required);
        if (n) aligned(name, x ? n : 0, y ? m : 0);
    };
#define ROWS(field, required) rows(#field, a.field, b.field, a.field##_len, b.field##_len, required)
    ROWS(trades, true);
    ROWS(equity_curve, true);
    ROWS(broker_state_hash, true);
    ROWS(trace, false);
    ROWS(trace_names, false);
    ROWS(security_diag, false);
#undef ROWS
    aligned("hashes/bars", a.broker_state_hash_len, bars);
    // Metrics and equity points contain only naturally aligned scalar blocks.
    // Compare individual fields on rows that can contain alignment padding.
#define SAME(field) require(std::memcmp(&a.field, &b.field, sizeof(a.field)) == 0, #field)
    SAME(total_trades); SAME(net_profit); SAME(metrics);
    SAME(input_bars_processed); SAME(script_bars_processed);
    SAME(security_feeds_total); SAME(security_eval_complete_total); SAME(security_eval_partial_total);
    SAME(magnifier_sub_bars_total); SAME(magnifier_sample_ticks_total);
    SAME(input_tf_seconds); SAME(script_tf_seconds); SAME(script_tf_ratio);
    SAME(needs_aggregation); SAME(bar_magnifier_enabled);
    for (int i = 0; i < bars; ++i) SAME(broker_state_hash[i]);
    for (std::int64_t i = 0; i < a.equity_curve_len; ++i) SAME(equity_curve[i]);
    for (int i = 0; i < a.trace_len; ++i) SAME(trace[i]);
    for (int i = 0; i < a.trace_names_len; ++i)
        require(a.trace_names[i] && b.trace_names[i] &&
                std::strcmp(a.trace_names[i], b.trace_names[i]) == 0, "trace name");
    for (int i = 0; i < a.security_diag_len; ++i) {
        SAME(security_diag[i].sec_id); SAME(security_diag[i].feed_count);
        SAME(security_diag[i].eval_complete_count); SAME(security_diag[i].eval_partial_count);
    }
    for (int i = 0; i < a.trades_len; ++i) {
        SAME(trades[i].entry_time); SAME(trades[i].exit_time);
        SAME(trades[i].entry_price); SAME(trades[i].exit_price);
        SAME(trades[i].pnl); SAME(trades[i].pnl_pct); SAME(trades[i].is_long);
        SAME(trades[i].max_runup); SAME(trades[i].max_drawdown);
        SAME(trades[i].qty); SAME(trades[i].commission);
        SAME(trades[i].entry_bar_index); SAME(trades[i].exit_bar_index);
        SAME(trades[i].open_at_end); SAME(trades[i].entry_commission);
    }
#undef SAME
}

const no::WorkingRequestCore& journal(const BacktestEngine& host) {
    return NativeExecutionConsumer::bound(host).request_core();
}

void compare_orders(const no::WorkingRequestCore& a, const no::WorkingRequestCore& b) {
    aligned("journal base", a.history_base(), 0, false);
    aligned("journal base", b.history_base(), 0, false);
    aligned("orders", a.history_end(), b.history_end());
    for (std::size_t i = 0; i < a.history_end(); ++i) {
        const auto x = no::encode_journal_record(a.history_at(i));
        const auto y = no::encode_journal_record(b.history_at(i));
        aligned("order bytes", x.size(), y.size());
        std::vector<std::byte> left(x.size()), right(y.size());
        const auto l = x.read(0, {left.data(), left.size()});
        const auto r = y.read(0, {right.data(), right.size()});
        require(l == detail::ScratchStatus::ok && r == detail::ScratchStatus::ok,
            "NOT COMPARED order read=" + std::to_string(static_cast<int>(l)) + "/"
            + std::to_string(static_cast<int>(r)));
        require(left == right, "order " + std::to_string(i));
    }
}

struct Sample {
    std::shared_ptr<detail::StoreMemory> memory;
    std::size_t before = 0, bytes = 0;
    int callbacks = 0;
    void begin() {
        before = heap::live_bytes;
        heap::recording = true;
    }
    void finish() {
        heap::recording = false;
        bytes = heap::live_bytes > before ? heap::live_bytes - before : 0;
        memory = detail::StoreMemory::current();
    }
};

enum class Input { feeds, days, subbars, definition };

void configure(BacktestEngine& host, bool capped) {
    host.set_broker_state_hash_recording(true);
    if (!capped) return;
    const pf_cache_policy_entry_v1 entry{PF_CACHE_KIND_TOTAL_MEMORY, 0, total};
    const pf_cache_policy_v1 policy{sizeof(policy), 1, 1, &entry, {}};
    aligned("policy", strategy_set_cache_policy_v1(&host, &policy), 0, false);
}

Bar price(std::int64_t time) { return {100, 101, 99, 100, 1, time}; }

struct Calendar : source::PineStrategyHost {
    Input which;
    int count;
    Sample sample;
    int requests = 0;

    Calendar(Input input, int n, bool capped) : which(input), count(n) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_trace_enabled(true);
        fixture_retain_all_events();
        configure(*this, capped);
        if (input == Input::feeds) {
            std::vector<Bar> feed;
            for (int i = 0; i < n; ++i) feed.push_back(price(start + i * kMsPerDay));
            aligned("feed", set_native_security_feed("D", feed.data(), n), 1);
        } else {
            set_syminfo_metadata("symbol_calendar_days", n);
            for (int i = 0; i < n; ++i) {
                set_syminfo_metadata("symbol_calendar_open:" + std::to_string(i), start + i * kMsPerDay);
                set_syminfo_metadata("symbol_calendar_close:" + std::to_string(i), start + (i + 1) * kMsPerDay);
            }
        }
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (which == Input::feeds) {
            register_security_eval(0, "D", input_tf_, false);
            register_security_eval(1, "W", input_tf_, false);
        }
    }
    void evaluate_security(int id, const Bar&, bool) override {
        if (id == 0) ++requests;
    }
    void on_source_bar(const Bar& bar) override {
        if (!sample.callbacks++) sample.finish();
        if (which == Input::days) {
            const auto& days = symbol_calendar();
            aligned("days", days.size(), count);
            if (sample.callbacks == 1)
                for (int i = 0; i < count; ++i)
                    require(days[i].first == start + i * kMsPerDay &&
                            days[i].second == start + (i + 1) * kMsPerDay, "day readback");
        }
        trace("price", bar.close);
        const auto missing = std::numeric_limits<double>::quiet_NaN();
        strategy_entry(sample.callbacks % 2 ? "buy" : "sell", sample.callbacks % 2,
                       missing, missing, 1);
    }
    void exercise() {
        std::array<Bar, bars> chart{};
        for (int i = 0; i < bars; ++i) chart[i] = price(start + i * kMsPerDay);
        sample.begin();
        run(chart.data(), bars, "60", "60");
        heap::recording = false;
        if (which == Input::feeds && !last_run_status()) aligned("feed callbacks", requests > 0, 1);
    }
};

void compare_day_errors(int n) {
    for (const bool missing : {true, false}) {
        const auto refuse = [=](bool capped) {
            Calendar host(Input::days, n, capped);
            // An earlier overlap must not mask the missing final day.
            host.set_syminfo_metadata("symbol_calendar_open:1", start);
            if (missing) host.set_syminfo_metadata("symbol_calendar_days", n + 1);
            const auto bar = price(start);
            host.run(&bar, 1, "60", "60");
            return std::make_pair(host.last_run_status(), host.last_error());
        };
        const auto a = refuse(false), b = refuse(true);
        const auto reason = missing ? "symbol calendar: session day " + std::to_string(n) +
            " of " + std::to_string(n + 1) + " is missing" : "symbol calendar: session days out of order";
        require(a == b && a.second.find(reason) != std::string::npos,
                "NOT COMPARED calendar errors='" + a.second + "'/'" + b.second + "' expected " + reason);
    }
}

struct Native final : NativeStrategyHost {
    Input which;
    int count;
    Sample sample;

    Native(Input input, int n, bool capped) : which(input), count(n) {
        configure(*this, capped);
        auto spec = l5_fixture::base_spec("inputs");
        spec.input_tf = spec.script_tf = "480";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 100000;
        spec.point_value = spec.account_fx = 1;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        spec.event_retention = NativeEventRetention::Full;
        if (input == Input::subbars) {
            auto& lower = spec.intrabar.value.emplace<IntrabarPath::lower_tf>();
            lower.tf = "1S";
            for (int i = 0; i < n; ++i) lower.bars.push_back(price(start + i * 1000LL));
        }
        aligned("native setup", configure_native(spec).status == NativeSetupStatus::Applied, 1);
    }
    void reload() {
        const auto& core = journal(*this);
        std::array<std::size_t, 4> positions{};
        for (std::size_t i = 0; i < positions.size(); ++i) {
            no::Request order{no::Transact{1}, "waiting", std::string(count, 'a' + i)};
            order.trigger = no::Limit{10};
            positions[i] = core.history_end();
            const auto handle = submit(order).handle.value();
            aligned("cancel", cancel(handle).status == no::CancelStatus::Cancelled, 1);
        }
        // Move the four commands past the capped journal's commit chunk.
        for (int i = 0; i < 64; ++i) {
            no::Request order{no::Transact{1}, "pad", ""};
            order.trigger = no::Limit{10};
            const auto handle = submit(order).handle.value();
            aligned("padding", cancel(handle).status == no::CancelStatus::Cancelled, 1);
        }
        const auto read = [&](int i) {
            const auto& row = std::get<no::AcceptedEvent>(core.history_at(positions[i]));
            const auto& text = row.request().comment;
            aligned("comment", text.size(), count);
            require(std::all_of(text.begin(), text.end(), [i](char c) { return c == 'a' + i; }),
                    "comment contents");
        };
        sample.begin();
        read(0);
        // One decoded row is the required working value. Measure retained
        // copies beyond it, counting its free when a later load evicts it.
        sample.before = heap::live_bytes;
        read(1);
        read(2);
        read(3);
        read(0);
        sample.finish();
    }
    void on_native_run_begin() override {
        if (which == Input::subbars) sample.begin();
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        if (!sample.callbacks++) {
            if (which == Input::subbars) {
                sample.finish();
                aligned("lower bars", context.sub_count, count);
            } else reload();
        }
        const auto units = sample.callbacks == 1 ? 1 : sample.callbacks % 2 ? 2 : -2;
        require(submit(no::Request{no::Transact{static_cast<double>(units)}, "turn", ""}).handle.has_value(),
                "order refused");
    }
    void exercise() {
        std::array<Bar, bars> chart{};
        for (int i = 0; i < bars; ++i) chart[i] = price(start + i * 8 * 3600000LL);
        run(chart.data(), bars);
        heap::recording = false;
    }
};

// Exercise the same two-pass child provider as the settlement bridge.
struct Batches final : NativeStrategyHost {
    bool fail_middle;
    int checked = 0;
    explicit Batches(bool fail) : fail_middle(fail) {
        configure(*this, true);
        auto spec = l5_fixture::base_spec("batch");
        spec.event_retention = NativeEventRetention::Full;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        aligned("batch setup", configure_native(spec).status == NativeSetupStatus::Applied, 1);
    }
    struct Interrupted {};
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        auto& consumer = NativeExecutionConsumer::bound(*this);
        const auto& core = consumer.request_core();
        const auto memory = detail::StoreMemory::current();
        aligned("limited batch", memory && memory->limited(), 1);
        const auto send = [&](int index, bool interrupt) {
            auto parent = std::make_shared<no::RequestDefinition>();
            parent->handle = {core.identity(), static_cast<std::uint64_t>(3 * index + 1)};
            parent->request = no::Request{no::Transact{1}, "parent", ""};
            no::ExecutionAppliedEvent fill;
            fill.cursor.point = context.coordinate;
            fill.definition = parent;
            fill.raw_price = fill.resolved_price = 100;
            fill.opened_units = fill.filled_working = 1;
            fill.cycle_after = 1;
            const std::size_t children = interrupt ? 2 : 1;
            std::size_t calls = 0;
            consumer.publish_settled_execution(*this, fill, 1, children, [&](std::size_t i) {
                // The first pass only counts births. In the second, accepting
                // child zero crosses 32 KiB. Its arm then forces a spill.
                if (++calls == 2 * children && interrupt) throw Interrupted{};
                auto child = std::make_shared<no::RequestDefinition>();
                child->handle = {core.identity(), parent->handle.incarnation + 1 + i};
                child->request.owner = no::WaitForApplied{parent->handle};
                child->request.label = "child";
                if (interrupt) child->request.comment.assign(65536, 'x');
                return child;
            });
        };
        // Eight fills, each with one new child: fill, acceptance, arm.
        // 24 < 32 slots, and even charging the shared child twice costs
        // less than 32 KiB. Single appends and batches both need 0 pages.
        constexpr int fills = 8;
        static_assert(3 * fills * (sizeof(no::RequestDefinition) + 16) < 32768);
        const auto journal_writes = [&] {
            const auto it = memory->transfers.find("pineforge-o1e2");
            return it == memory->transfers.end() ? std::uint64_t{0} : it->second.first;
        };
        const auto before = journal_writes();
        for (int i = 0; i < fills; ++i) send(i, false);
        aligned("batch rows", core.history_end(), fills * 3);
        if (!fail_middle) {
            const auto stats = core.native_window_stats();
            // The store's peak equals the entire retained sequence iff
            // none of these rows left the resident tail before the last push.
            aligned("resident/total", stats.journal.rows, core.history_end());
            aligned("journal bytes before/after", before, journal_writes(), false);
        } else {
            const auto bytes = [&](std::size_t i) {
                const auto record = no::encode_journal_record(core.history_at(i));
                std::vector<std::byte> data(record.size());
                aligned("encoded row", !data.empty() &&
                    record.read(0, {data.data(), data.size()}) == detail::ScratchStatus::ok, 1);
                return data;
            };
            std::vector<std::vector<std::byte>> prior;
            for (std::size_t i = 0; i < core.history_end(); ++i) prior.push_back(bytes(i));
            bool interrupted = false;
            try { send(fills, true); } catch (const Interrupted&) { interrupted = true; }
            aligned("interrupted", interrupted, 1);
            require(memory->transfers.count("pineforge-o1e2") != 0,
                    "NOT COMPARED journal backing opens=0/>0");
            aligned("rollback end", core.history_end(), prior.size());
            for (std::size_t i = 0; i < prior.size(); ++i)
                require(prior[i] == bytes(i), "rollback row " + std::to_string(i));
            send(fills, false);
            aligned("retry end", core.history_end(), prior.size() + 3);
            require(std::get<no::ArmedEvent>(core.history().back()).definition->request.comment.empty(),
                    "retry returned abandoned child");
        }
        ++checked;
    }
};

bool batch_case(bool fail) try {
    struct Observe {
        bool previous = std::exchange(detail::StoreMemory::observe, true);
        ~Observe() { detail::StoreMemory::observe = previous; }
    } observe;
    Batches host(fail);
    const auto bar = price(start);
    host.run(&bar, 1);
    require(!host.last_run_status() && host.last_error().empty(),
            "NOT COMPARED batch status=" + std::to_string(host.last_run_status()) +
            "/0 error='" + host.last_error() + "'/''");
    aligned("batch callbacks", host.checked, 1);
    return true;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << (fail ? "batch rollback" : "batch packing") << ": " << error.what() << '\n';
    return false;
}

struct Reading { std::size_t bytes, peak; };

template<class Host>
Reading run_pair(Input which, int n, Store store) {
    Host reference(which, n, false), limited(which, n, true);
    const auto status = [&] {
        const auto a = reference.last_run_status(), b = limited.last_run_status();
        require(!a && !b && reference.last_error().empty() && limited.last_error().empty(),
                "NOT COMPARED status=" + std::to_string(a) + "/" + std::to_string(b) +
                " errors='" + reference.last_error() + "'/'" + limited.last_error() + "'");
    };
    reference.exercise();
    limited.exercise();
    status();
    aligned("callbacks", reference.sample.callbacks, limited.sample.callbacks);
    aligned("callbacks/bars", limited.sample.callbacks, bars);
    Report a, b;
    reference.fill_report(&a.value);
    limited.fill_report(&b.value);
    status();
    compare(a.value, b.value);
    compare_orders(journal(reference), journal(limited));
    const auto& memory = limited.sample.memory;
    aligned("store memory", bool(memory), 1);
    const auto original = which == Input::definition ? static_cast<std::size_t>(n) - 32768
        : n * (which == Input::subbars ? sizeof(const Bar*) : 2 * sizeof(std::int64_t));
    require(original > memory->limit(store), "NOT COMPARED bytes/share=" +
            std::to_string(original) + "/" + std::to_string(memory->limit(store)));
    require(memory->peak() <= total, "store peak=" + std::to_string(memory->peak()) +
            "/" + std::to_string(total));
    std::cout << "n=" << n << " live=" << limited.sample.bytes << " peak=" << memory->peak()
              << " store=" << memory->peak(store) << " orders=" << journal(limited).history_end()
              << " hashes=" << b.value.broker_state_hash_len << '\n';
    return {limited.sample.bytes, memory->peak(store)};
}

// The list of all trading days is asked by the date. So the date of each of its rows stays in memory, also with a limit
// (on_list in src/trading_day.cpp). They are worked out once for a list and don't grow with the rows of the run, and
// its memory plan counts them.
constexpr std::size_t date_bytes = sizeof(std::int64_t);

// `kept`: so many bytes stay in memory of each row that is handed in.
template<class Host>
bool growth(const char* name, Input which, int n, Store store, std::size_t kept = 0) try {
    const auto a = run_pair<Host>(which, n, store);
    const auto b = run_pair<Host>(which, 2 * n, store);
    // Allow one lazily allocated scratch page at a different block boundary.
    constexpr std::size_t allowance = 4096;
    const auto due = a.bytes + n * kept;
    require(std::max(due, b.bytes) - std::min(due, b.bytes) <= allowance,
            "live bytes N/2N=" + std::to_string(a.bytes) + "/" + std::to_string(b.bytes) + ", due with 2N " +
            std::to_string(due));
    require(a.peak && b.peak, "NOT COMPARED store peak N/2N=" + std::to_string(a.peak) +
            "/" + std::to_string(b.peak) + " expected both >0");
    if (which == Input::days) compare_day_errors(n);
    return true;
} catch (const std::exception& error) {
    heap::recording = false;
    std::cerr << "FAIL " << name << ": " << error.what() << '\n';
    return false;
}

// A thread keeps the days of the last few symbols that were asked for. Each run takes a place for its own, and a place
// stays once it is made. So the bytes of the first runs say nothing of their rows, and nobody compares them.
bool first_runs() try {
    for (std::size_t runs = 0; runs < internal::most_kept_symbols; runs += 2)
        (void)run_pair<Calendar>(Input::feeds, 4096, Store::calendar);
    return true;
} catch (const std::exception& error) {
    heap::recording = false;
    std::cerr << "FAIL first runs: " << error.what() << '\n';
    return false;
}

// pineforge-live names the days first and sets the limit on the same strategy. Both lists of them are in memory whole
// then, and the run has to bring them into their share.
struct DaysBeforeLimit final : Calendar {
    DaysBeforeLimit(Input input, int n, bool capped) : Calendar(input, n, false) { configure(*this, capped); }
};
bool days_before_limit() try {
    const auto reading = run_pair<DaysBeforeLimit>(Input::days, 4096, Store::days);
    require(reading.peak, "NOT COMPARED store peak=0");
    return true;
} catch (const std::exception& error) {
    heap::recording = false;
    std::cerr << "FAIL days before the limit: " << error.what() << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = first_runs();
    ok &= growth<Calendar>("feeds", Input::feeds, 4096, Store::calendar);
    ok &= growth<Calendar>("days", Input::days, 4096, Store::days, date_bytes);
    ok &= days_before_limit();
    // No sub-bar store: the driver log is the existing consumer of this walk.
    ok &= growth<Native>("subbars", Input::subbars, 8192, Store::events);
    ok &= growth<Native>("definition", Input::definition, 131072, Store::events);
    ok &= batch_case(false);
    ok &= batch_case(true);
    return ok ? 0 : 1;
}
