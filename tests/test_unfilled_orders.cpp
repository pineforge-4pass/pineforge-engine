// Orders that a script places again and again and that never fill. However long
// such a run, its event journal holds no more than 1,024 rows and those of one
// bar, and its work files stay under one fixed size. Where every bar trades and
// places many orders after that, the journal's file holds the rows of one bar.
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/native_execution_consumer.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
using detail::ScratchRun;
namespace no = native_order;

constexpr double no_price = std::numeric_limits<double>::quiet_NaN();
constexpr std::size_t kept_rows = 1024;
constexpr std::size_t rows_per_bar = 16; // no script below writes more
constexpr std::uint64_t file_limit = 1 << 20;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

// Walk the list of the run's open work files. A file has the number of its
// name in the list that `names` declares, or zero.
struct Head {
    using Pointer = ScratchRun::Part* ScratchRun::*;
    friend Pointer member(Head);
};
template<Head::Pointer P>
struct Reader { friend Head::Pointer member(Head) { return P; } };
template struct Reader<&ScratchRun::head_>;

constexpr std::size_t other_files = 0, journal_files = 1, table_files = 2, text_files = 3;
using Sizes = std::array<std::uint64_t, 4>;

struct FileNames {
    ScratchRun::IoCounter names[3] = {{"pineforge-o1e2"}, {"order"}, {"order-link-views"}};
    ScratchRun::IoScope scope{names};
};

Sizes file_sizes() {
    Sizes sizes{};
    const auto run = ScratchRun::current();
    if (!run) return sizes;
    for (auto* part = run.get()->*member(Head{}); part; part = part->next)
        sizes[part->io_class] += part->size;
    return sizes;
}

const no::WorkingRequestCore& journal(const BacktestEngine& host) {
    return NativeExecutionConsumer::bound(host).request_core();
}

std::size_t journal_rows(const BacktestEngine& host) {
    return journal(host).history_end() - journal(host).history_base();
}

// One-minute bars. Each walks 100, 102, 96 and 99.
std::vector<Bar> minutes(int count) {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i)
        bars.push_back({100, 102, 96, 99, 10, std::int64_t{i} * 60000});
    return bars;
}

struct Script : source::PineStrategyHost {
    int calls = 0;
    std::size_t most_rows = 0;
    Sizes most_bytes{};

    explicit Script(double capital = 1e9, bool every_tick = false) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = 100;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.calc_on_every_history_tick = every_tick;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
    }
    void snapshot_script_state() override {}
    void restore_script_state() override {}
    void commit_script_state() override {}

    virtual void send(int call) = 0;
    void on_source_bar(const Bar&) override {
        most_rows = std::max(most_rows, journal_rows(*this));
        const auto sizes = file_sizes();
        for (std::size_t i = 0; i < sizes.size(); ++i)
            most_bytes[i] = std::max(most_bytes[i], sizes[i]);
        send(calls++);
    }
};

// A run that stopped early proves nothing about its journal.
void walk(Script& host, const std::vector<Bar>& bars, int calls) {
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    require(!host.last_run_status() && host.last_error().empty() && host.calls == calls,
            "NOT COMPARED: calculations " + std::to_string(host.calls) + '/' + std::to_string(calls)
                + ", error '" + host.last_error() + '\'');
}

// The price moves with every call: an order that stays as it was writes no row.
struct Waiting final : Script {
    const std::string kind;
    explicit Waiting(const std::string& name) : Script(1e9, name == "ticks"), kind(name) {}
    void send(int i) override {
        if (kind == "cancelled") {
            strategy_cancel("again");
            strategy_order("again", true, 1, 50);
        } else if (kind == "bracket") {
            strategy_entry("again", true, 50 + i % 2, no_price, 1);
            strategy_exit("out", "again", 60 + i % 2, 40 + i % 2);
        } else if (kind == "moving") {
            strategy_order("again", true, 1, no_price, 200 + i % 50);
        } else {
            strategy_order("again", true, 1, 50 + i % 2);
        }
    }
};

void limit_memory(Script& host) {
    const pf_cache_policy_entry_v1 entry{PF_CACHE_KIND_TOTAL_MEMORY, 0, 1 << 20};
    const pf_cache_policy_v1 policy{sizeof(policy), 1, 1, &entry, {}};
    require(strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&host), &policy) == 0,
            "NOT COMPARED: " + host.last_error());
}

bool bounded(const std::string& kind, int bars) {
    const bool ticks = kind == "ticks", limited = kind == "limited";
    const auto tape = minutes(bars);
    FileNames names;
    Waiting host(kind);
    if (limited) limit_memory(host);
    const int calls = ticks ? 4 * bars : bars;
    walk(host, tape, calls);
    const auto written = journal(host).history_end();
    const auto most = std::max(host.most_rows, journal_rows(host));
    require(written >= static_cast<std::size_t>(calls)
                && written <= rows_per_bar * static_cast<std::size_t>(bars)
                && !host.closed_trade_count() && !host.physical_position().lot_count,
            "NOT COMPARED: rows " + std::to_string(written) + " in " + std::to_string(bars)
                + " bars, or a fill");
    // Notes about ticks, and under a limit the equity curve, grow in files of
    // their own. Look at the journal's file alone there. Under a limit it gets
    // rows long before 1,024 stand, and then all of them go at the bar's end.
    // Expectation corrected: bytes there as a bar begins, not 0 -> 0, because no
    // row waits in that file any more (kept_journal_rows, pine_strategy_host.hpp).
    std::uint64_t bytes = host.most_bytes[journal_files];
    if (!ticks && !limited)
        for (const auto file : {other_files, table_files, text_files}) bytes += host.most_bytes[file];
    // native-engine.md: a bar with a row in the journal's file lets go of all rows. So few wait, none there.
    const bool ok = most <= kept_rows + rows_per_bar && journal(host).history_base() != 0
        && bytes <= file_limit && (!limited || (bytes == 0 && most < kept_rows / 2));
    (ok ? std::cout << "PASS " : std::cerr << "FAIL ") << kind << ": bars=" << bars
        << " rows written=" << written << " most kept=" << most << '/' << kept_rows + rows_per_bar
        << " bytes in files=" << bytes << '/' << file_limit
        << " (journal " << host.most_bytes[journal_files] << ", tables " << host.most_bytes[table_files]
        << ", texts " << host.most_bytes[text_files] << ", others " << host.most_bytes[other_files] << ")\n";
    return ok;
}

// Ten units at 120 cost all the money there is. The price jumps to 130, so
// their fill is refused, long after the journal let go of their placement.
constexpr int refused_bars = 2000, jump = 1990;
struct Refused final : Script {
    int placements = 0;
    std::vector<no::MatchRejectedEvent> refusals;

    explicit Refused(bool whole) : Script(1200) {
        if (whole) fixture_retain_all_events();
        set_broker_state_hash_recording(true);
    }
    void send(int i) override {
        if (i == 0) strategy_order("dear", true, 10, no_price, 120, "", 0, "all the money");
        if (i == jump) {
            for (const auto& row : native_events(0)) {
                if (!row.command) continue;
                if (const auto* order = std::get_if<no::AcceptedEvent>(&*row.command))
                    placements += order->request().label == "dear";
                else if (const auto* refusal = std::get_if<no::MatchRejectedEvent>(&*row.command))
                    refusals.push_back(*refusal);
            }
        }
        if (i == jump + 2) strategy_order("buy", true, 1);
        if (i == jump + 4) strategy_close("buy");
        strategy_order("again", true, 1, 50 + i % 2);
    }
};

struct Report {
    ReportC value{};
    explicit Report(const BacktestEngine& host) { host.fill_report(&value); }
    Report(const Report&) = delete;
    ~Report() { BacktestEngine::free_report(&value); }
};

void same_report(const ReportC& x, const ReportC& y) {
    bool same = x.total_trades == y.total_trades && x.trades_len == y.trades_len;
    for (decltype(y.trades_len) i = 0; same && i < y.trades_len; ++i) {
        const auto& a = x.trades[i];
        const auto& b = y.trades[i];
        same = a.entry_bar_index == b.entry_bar_index && a.exit_bar_index == b.exit_bar_index
            && a.entry_price == b.entry_price && a.exit_price == b.exit_price
            && a.qty == b.qty && a.pnl == b.pnl;
    }
    require(same, "FAIL: a trade moved");
    require(x.equity_curve_len == y.equity_curve_len
                && !std::memcmp(x.equity_curve, y.equity_curve,
                                static_cast<std::size_t>(y.equity_curve_len) * sizeof(*y.equity_curve)),
            "FAIL: the equity curve moved");
    require(x.broker_state_hash_len == y.broker_state_hash_len
                && std::equal(y.broker_state_hash, y.broker_state_hash + y.broker_state_hash_len,
                              x.broker_state_hash),
            "FAIL: a state hash moved");
}

void refused() {
    auto tape = minutes(refused_bars);
    tape[jump] = {130, 130, 130, 130, 10, std::int64_t{jump} * 60000};
    // The buy goes in at 100 and comes out at 104.
    tape[jump + 5].open = tape[jump + 5].high = 104;
    Refused host(false), whole(true);
    walk(host, tape, refused_bars);
    walk(whole, tape, refused_bars);
    require(whole.placements == 1 && whole.refusals.size() == 1,
            "NOT COMPARED: placements " + std::to_string(whole.placements) + "/1, refusals "
                + std::to_string(whole.refusals.size()) + "/1 in the whole journal");
    require(host.placements == 0, "FAIL: the journal still holds a placement of 1,990 bars ago");
    require(host.refusals.size() == 1, "FAIL: refusals " + std::to_string(host.refusals.size()) + "/1");

    // Only the time of its placement is missing in the refusal.
    const auto says = [](const no::MatchRejectedEvent& event) {
        const auto& order = event.request();
        const auto* units = std::get_if<no::Transact>(&order.intent);
        const auto* stop = std::get_if<no::Stop>(&order.trigger);
        return order.label == "dear" && order.comment == "all the money"
            && units && units->signed_units == 10 && stop && stop->price == 120
            && event.reason == no::MatchRejectReason::HostPrecommit && event.attempted_terms
            && event.attempted_terms->resolved_price == 130 && event.attempted_terms->units == 10;
    };
    const auto& a = host.refusals.front();
    const auto& b = whole.refusals.front();
    require(says(b), "NOT COMPARED: another refusal in the whole journal");
    require(says(a) && a.handle().incarnation == b.handle().incarnation
                && a.request().call_ordinal == b.request().call_ordinal,
            "FAIL: the refusal names another order, size or price");

    const Report first(host), second(whole);
    const auto& x = first.value;
    const auto& y = second.value;
    require(y.total_trades == 1 && y.trades_len == 1 && y.trades[0].pnl == 4
                && y.equity_curve_len > 0 && y.broker_state_hash_len == refused_bars,
            "NOT COMPARED: one trade with a profit of 4, equity points and state hashes expected");
    same_report(x, y);
    std::cout << "PASS refused\n";
}

// With a memory limit the journal soon writes to its file, and that is only given back as a
// whole. Every bar here has a fill and then places more than stays in memory: 25 lots with an
// exit each, all closed on the next bar, or 100 waiting orders whose price moves.
struct Trading final : Script {
    const bool lots;
    const int bars;
    std::uint64_t first_tenth = 0, later = 0, written = 0;

    Trading(bool with_lots, int length) : lots(with_lots), bars(length) {
        source::StrategyOverrides overrides;
        overrides.pyramiding = 25;
        set_strategy_override(overrides);
        set_broker_state_hash_recording(true);
    }
    void send(int i) override {
        auto& most = i < bars / 10 ? first_tenth : later;
        most = std::max(most, file_sizes()[journal_files]);
        if (const auto& memory = detail::StoreMemory::current())
            written = memory->transfers["pineforge-o1e2"].first;
        const auto name = [](const char* kind, int k) { return kind + std::to_string(100 + k); };
        if (!lots) strategy_order("now", i % 2 == 0, 1);
        for (int k = 0; k < (lots ? 25 : 100); ++k) {
            if (lots) {
                strategy_entry(name("L", k), true, no_price, no_price, 1);
                strategy_exit(name("X", k), name("L", k), 101, 50);
            } else {
                strategy_order(name("W", k), true, 1, 50 + i % 2);
            }
        }
    }
};

void given_back(bool lots) {
    constexpr int bars = 1000;
    struct Observe {
        const bool previous = std::exchange(detail::StoreMemory::observe, true);
        ~Observe() { detail::StoreMemory::observe = previous; }
    } observe;
    const auto tape = minutes(bars);
    FileNames names;
    Trading host(lots, bars), plain(lots, bars);
    limit_memory(host);
    walk(host, tape, bars);
    walk(plain, tape, bars);
    std::cout << (lots ? "25 lots with an exit each" : "a trade and 100 waiting orders") << " a bar, " << bars
              << " bars: most bytes in the journal's file in the first tenth " << host.first_tenth << ", later "
              << host.later << ", written in all " << host.written << std::endl;
    require(plain.closed_trade_count() >= bars / 3 && host.written >= std::uint64_t{1000} * bars,
            "NOT COMPARED: closed trades " + std::to_string(plain.closed_trade_count()) + "/"
                + std::to_string(bars / 3) + ", bytes written " + std::to_string(host.written));
    require(host.later <= host.first_tenth, "FAIL: the journal's file grows with the run");
    same_report(Report(host).value, Report(plain).value);
}

// Fresh names and comments at every bar or, with no orders given, one name
// with another quantity. An order reader that never reads on keeps the whole
// journal, so each script runs once with it and once without.
struct Fresh final : Script {
    const int orders, bars;
    const bool whole;
    Sizes half{}, end{};

    Fresh(int count, int length, bool keep) : orders(count), bars(length), whole(keep) {}
    void send(int i) override {
        if (!i && whole) native_acknowledge_order_events(0);
        if (i == bars / 2) half = file_sizes();
        if (i == bars - 1) end = file_sizes();
        if (!orders) strategy_order("again", true, 1 + i, 50 + i % 2);
        for (int k = 0; k < orders; ++k) {
            const auto text = [k](const char* what, int bar) {
                return what + std::to_string(bar) + '-' + std::to_string(k);
            };
            if (i) strategy_cancel(text("order ", i - 1));
            strategy_order(text("order ", i), true, 1, 50, no_price, "", 0, text("comment ", i));
        }
    }
};

bool print_files(int orders) {
    constexpr int bars = 20000;
    const auto tape = minutes(bars);
    bool ok = true;
    for (const bool whole : {true, false}) {
        FileNames names;
        Fresh host(orders, bars, whole);
        walk(host, tape, bars);
        const auto a_bar = [&](std::size_t kind) {
            return (static_cast<double>(host.end[kind]) - static_cast<double>(host.half[kind]))
                / (bars - 1 - bars / 2);
        };
        std::cout << (orders ? std::to_string(orders) + " fresh names a bar" : "one name, another quantity a bar")
                  << (whole ? ", whole journal" : ", as it runs") << ": bytes a bar in files, journal "
                  << a_bar(journal_files) << ", tables " << a_bar(table_files) << ", texts "
                  << a_bar(text_files) << ", others " << a_bar(other_files) << ", together "
                  << a_bar(journal_files) + a_bar(table_files) + a_bar(text_files) + a_bar(other_files)
                  << "; most rows kept " << host.most_rows << '\n';
        if (whole) {
            require(!journal(host).history_base() && host.most_rows >= static_cast<std::size_t>(bars),
                    "NOT COMPARED: the reader did not keep the journal");
        } else if (!journal(host).history_base() || host.most_rows > kept_rows + rows_per_bar) {
            std::cerr << "FAIL: rows kept " << host.most_rows << '/' << kept_rows + rows_per_bar << '\n';
            ok = false;
        }
    }
    return ok;
}
} // namespace

int main(int argc, char** argv) try {
    const std::string row = argc == 2 ? argv[1] : "";
    if (row == "refused") {
        refused();
        return 0;
    }
    if (row == "filled_lots" || row == "filled_order") {
        given_back(row == "filled_lots");
        return 0;
    }
    if (row == "names") {
        bool ok = true;
        for (const int orders : {1, 2, 4}) ok &= print_files(orders);
        return ok ? 0 : 1;
    }
    if (row == "sizes") return print_files(0) ? 0 : 1;
    for (const char* kind : {"replaced", "ticks", "cancelled", "bracket", "moving", "limited"}) {
        if (row != kind) continue;
        const int bars = row == "replaced" ? 20000 : 5000;
        const bool once = bounded(row, bars), twice = bounded(row, 2 * bars);
        return once && twice ? 0 : 1;
    }
    std::cerr << "usage: test_unfilled_orders "
                 "replaced|ticks|cancelled|bracket|moving|limited|refused|filled_lots|filled_order|names|sizes\n";
    return 2;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
