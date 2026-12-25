// Real Pine runs whose entry ids recur, fill the book, or wait in great numbers.
#include "global_allocation_replacement.hpp"
#include "order_link_replay.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}

// Successful Pine commands use ordinary IDs. The command-door regression
// separately pins NUL refusal.
std::string host_id_for(std::size_t n) {
    return "census-entry-" + std::to_string(n) + "/tail";
}

class IdHost final : public pineforge::source::PineStrategyHost {
public:
    explicit IdHost(int period) : period_(period) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.process_orders_on_close = true;
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }
    void on_source_bar(const pineforge::Bar&) override {
        const int i = pine_bar_index();
        if (i % 4 == 0) {
            const auto ordinal = static_cast<std::size_t>(i / 4);
            active_ = host_id_for(period_ == 0 ? ordinal : ordinal % static_cast<std::size_t>(period_));
            const auto na = std::numeric_limits<double>::quiet_NaN();
            strategy_entry(active_, true, na, na, 1.0);
        } else if (i % 4 == 1) {
            strategy_close(active_);
        }
    }
private:
    int period_;
    std::string active_;
};

std::vector<pineforge::Bar> chart() {
    std::vector<pineforge::Bar> bars(256);
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i] = {100.0, 101.0, 99.0, 100.0, 1000.0,
                   1736121600000LL + static_cast<std::int64_t>(i) * 60000};
    return bars;
}

class SlotCountHost final : public pineforge::source::PineStrategyHost {
public:
    static constexpr int kEntries = 256;

    SlotCountHost() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1e12;
        config.margin_long = config.margin_short = 0.0;
        config.pyramiding = 5000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }

    void on_source_bar(const pineforge::Bar&) override {
        const auto i = pine_bar_index();
        const auto& run = pineforge::source::OrderLinkTest::active(link_);
        const auto& machine = run.machine;
        const auto allocations = global_allocation::allocations;
        global_allocation::refusing = true;
        last_slots = static_cast<int>(machine.book().size());
        std::size_t opened = 0;
        for (const auto& lot : machine.lots()) {
            const auto found = run.list_index(lot.number);
            if (found && run.entry_lots[*found].steps == lot.steps
                && lot.steps * run.market.step == 1.0) ++opened;
        }
        global_allocation::refusing = false;
        require(global_allocation::allocations == allocations, "book size and slot walk allocate nothing");
        require(last_slots == i && opened == machine.book().size() && opened == run.openings.size()
                && opened == run.entry_lots.size() && opened <= run.settings.entries,
                "projected slots before entry differ from the held one-unit lots or exceed cap");
        if (i < kEntries) {
            const auto na = std::numeric_limits<double>::quiet_NaN();
            strategy_entry("slot-" + std::to_string(i), true, na, na, 1.0);
            require(machine.book().size() == opened + 1 && machine.book().back().lot == 0,
                    "market entry must reserve one additional slot before its fill");
        }
        if (i == kEntries) checked_slots = true;
    }

    int last_slots = 0;
    bool checked_slots = false;
};

void slot_count_one_pass_and_no_allocation() {
    auto bars = chart();
    bars.resize(static_cast<std::size_t>(SlotCountHost::kEntries + 1), bars.back());
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i].timestamp = 1736121600000LL + static_cast<std::int64_t>(i) * 60000;
    SlotCountHost host;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(host.last_error().empty(), host.last_error().c_str());
    require(host.checked_slots && host.last_slots == SlotCountHost::kEntries,
            "machine holds all 256 openings");
    require(host.live_position_size() == SlotCountHost::kEntries, "one unit per held slot");
}

void real_host_recurrence() {
    const auto bars = chart();
    const auto expected_trades = static_cast<int>(bars.size() / 4);
    for (const int period : {0, 1, 31}) {
        IdHost host(period);
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
                 pineforge::MagnifierDistribution::ENDPOINTS);
        require(host.last_error().empty(), host.last_error().c_str());
        require(host.trade_count() == expected_trades, "public host did not complete its trade population");
        for (int i = 0; i < host.trade_count(); ++i) {
            const auto& trade = host.get_trade(i);
            const auto id = host_id_for(static_cast<std::size_t>(period == 0 ? i : i % period));
            require(trade.entry_id == id && trade.qty == 1.0 && !trade.open_at_end,
                    "public host changed recurring id or lot identity");
        }
        // Run the same host again, rather than only fresh hosts: the second
        // run must not see an id of the first.
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
                 pineforge::MagnifierDistribution::ENDPOINTS);
        require(host.last_error().empty() && host.trade_count() == expected_trades, "id-table run reset");
    }
}

struct TemporaryDirectorySetting {
    bool was_set = std::getenv("TMPDIR") != nullptr;
    std::string previous = was_set ? std::getenv("TMPDIR") : "";
    ~TemporaryDirectorySetting() {
        if (was_set) ::setenv("TMPDIR", previous.c_str(), 1);
        else ::unsetenv("TMPDIR");
    }
};

void real_host_io_failure() {
    const auto bars = chart();
    IdHost host(0);
    TemporaryDirectorySetting saved;
    // /dev/null is a file: a scratch child of it cannot be created on either
    // target platform, independent of the run uid's directory permissions.
    require(::setenv("TMPDIR", "/dev/null/pineforge-id-test", 1) == 0, "set bad scratch directory");
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false, 4,
             pineforge::MagnifierDistribution::ENDPOINTS);
    require(!host.last_error().empty(), "disk failure did not fail the run");
    require(std::string(pineforge::run_failure_code_of(host)) == "scratch_io_failed",
            "scratch failure lost its typed code at the run catcher");
}

// The run lists every open lot once, at each calculation, and drops the closed ones.
class SettledLotsHost final : public pineforge::source::PineStrategyHost {
public:
    SettledLotsHost(bool on_close, bool coof) {
        pineforge::source::PineStrategyConfig config;
        config.process_orders_on_close = on_close;
        config.calc_on_order_fills = coof;
        config.margin_long = config.margin_short = 0.0;
        config.pyramiding = 4;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }
    void on_source_bar(const pineforge::Bar&) override {
        const auto& run = pineforge::source::OrderLinkTest::active(link_);
        const auto& lots = run.machine.lots();
        require(lots.size() == run.entry_lots.size()
                && run.openings.size() <= lots.size() + run.entry_lots.size(),
                "settled slot population differs from the machine");
        require(lots.size() <= run.settings.entries, "open slots exceeded the declared cap");
        const auto i = pine_bar_index();
        if (i == previous_) return;
        previous_ = i;
        const auto na = std::numeric_limits<double>::quiet_NaN();
        switch (i % 12) {
        case 0: strategy_entry("A", true, na, na, 2.0); break;
        case 1: strategy_exit("partial", "A", 100.0, na, na, na, na, 50.0); break;
        case 3: strategy_entry("B", false, na, na, 2.0); break;
        case 5: strategy_close_all(); break;
        case 7: strategy_entry("C", true, na, na, 2.0); break;
        case 8: strategy_exit("stop", "C", na, 99.0); break;
        case 10: strategy_close_all(); break;
        default: break;
        }
    }
private:
    int previous_ = -1;
};

void open_lots_match_the_machine() {
    const auto bars = chart();
    for (const bool on_close : {false, true}) {
        for (const bool coof : {false, true}) {
            SettledLotsHost host(on_close, coof);
            host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
            require(host.last_error().empty(), host.last_error().c_str());
            bool partial = false, long_side = false, short_side = false;
            for (int i = 0; i < host.trade_count(); ++i) {
                const auto t = host.get_trade(i);
                partial = partial || (t.entry_id == "A" && t.qty == 1.0);
                long_side = long_side || t.is_long;
                short_side = short_side || !t.is_long;
            }
            require(partial && long_side && short_side,
                    "the script really fills, partially exits and reverses");
        }
    }
}

class DenseHost final : public pineforge::source::PineStrategyHost {
public:
    explicit DenseHost(bool jailed = false, int period = 0)
        : period_(period) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1e12;
        config.margin_long = config.margin_short = 0.0;
        config.pyramiding = 5000;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.25);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        if (jailed) {
            pf_scratch_tables_v1 descriptor{};
            descriptor.struct_size = static_cast<std::uint32_t>(sizeof descriptor);
            descriptor.version = 1;
            descriptor.backend = PF_SCRATCH_TABLE_BOUNDED_MEMORY;
            require(set_scratch_tables_v1(&descriptor) == 0, "select jailed scratch tables");
        }
    }
    void on_source_bar(const pineforge::Bar&) override {
        const auto i = pine_bar_index();
        const auto na = std::numeric_limits<double>::quiet_NaN();
        const auto slot = period_ == 0 ? i : i % period_;
        const auto id = "dense-" + std::to_string(slot);
        const auto exit_id = "exit-" + std::to_string(slot);
        if (period_ != 0 && i >= period_) {
            strategy_cancel(exit_id);
            strategy_cancel(id);
        }
        strategy_entry(id, true, 1.0, na, 1.0); // Never fills on this chart.
        strategy_exit(exit_id, id, na, 50.0);
        const auto& s = pineforge::source::OrderLinkTest::active(link_).machine.state();
        const auto n = static_cast<std::size_t>(period_ ? std::min(i + 1, period_) : i + 1);
        require(s.orders.size() == n && s.cover.size() == n && s.lots.empty()
                && s.seen.size() == n && s.seen_at.size() == n,
                "expected one waiting bracket and one order per distinct id");
        require(s.orders.back().terms.key == id && s.cover.back().waiting
                && s.cover.back().terms.key == exit_id && s.cover.back().scope.id == id
                && s.cover.back().legs.size() == 1, "wrong pending entry or bracket");
        if (i == 127) at_128 = s.orders.size() + s.cover.size();
        if (i == 255) at_256 = s.orders.size() + s.cover.size();
    }
    std::size_t at_128 = 0, at_256 = 0;
private:
    int period_;
};

void rolling_modulo_pending_population() {
    constexpr int period = 64;
    auto bars = chart();
    bars.resize(512, bars.back()); // Eight complete wraps of each modulo slot.
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i].timestamp = 1736121600000LL + static_cast<std::int64_t>(i) * 60000;
    for (const bool jailed : {false, true}) {
        DenseHost rolling(jailed, period);
        rolling.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        require(rolling.last_error().empty(), rolling.last_error().c_str());
        require(rolling.trade_count() == 0
                && rolling.at_128 == 2 * period && rolling.at_256 == 2 * period
                && rolling.pending_order_count() == 2 * period,
                "one resting limit and one waiting exit per modulo slot");
    }
}

void dense_pending_population(bool jailed) {
    for (const int n : {256, 512}) {
        auto bars = chart();
        bars.resize(static_cast<std::size_t>(n), bars.back());
        for (int i = 0; i < n; ++i) bars[i].timestamp = 1736121600000LL + i * 60000LL;
        DenseHost host(jailed);
        host.run(bars.data(), n, "1", "1");
        require(host.last_error().empty(), host.last_error().c_str());
        require(host.trade_count() == 0, "dense entries really remain pending");
        require(host.at_128 == 2 * 128 && host.at_256 == 2 * host.at_128
                && host.pending_order_count() == 2 * n,
                "dense queue must grow by one order and one cover per id");
    }
}

} // namespace

int main() {
    try {
        real_host_recurrence();
        real_host_io_failure();
        slot_count_one_pass_and_no_allocation();
        open_lots_match_the_machine();
        dense_pending_population(false);
        dense_pending_population(true);
        rolling_modulo_pending_population();
        std::puts("adapter id storage: OK");
    } catch (const std::exception& error) {
        global_allocation::refusing = false;
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
