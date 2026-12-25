// Exits that fill on one bar are closed trades in the order of their fills. Showing the
// open lot again at another price leaves them alone and takes no memory for them.
// Derived from rule 13 (machine play); no TradingView reading
#include <pineforge/source/pine_strategy_host.hpp>

#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using SourceHost = source::PineStrategyHost;

int failures = 0;
#define CHECK(condition) do {                                                  \
    if (!(condition)) {                                                        \
        ++failures;                                                            \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);  \
    }                                                                          \
} while (false)

template<class Tag, typename Tag::type Member>
struct PrivateAccess {
    friend typename Tag::type access(Tag) { return Member; }
};
struct PublishTag {
    using type = void (SourceHost::*)(const Bar&);
    friend type access(PublishTag);
};
template struct PrivateAccess<PublishTag, &SourceHost::scheduler_record_range_end>;

struct Host final : SourceHost {
    std::array<Bar, 4> bars{};
    const std::size_t exits;

    // The three nearest limits belong to s2, s1 and s0, in that order.
    static std::string exit_name(std::size_t offset) {
        if (offset <= 3) return "s" + std::to_string(3 - offset);
        if (offset == 4) return "unknown";
        return "limit-" + std::to_string(offset);
    }

    explicit Host(std::size_t population) : exits(population) {
        source::PineStrategyConfig config;
        // Fund the largest opening, including the two units outside the limits.
        config.initial_capital = 1000000.0;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        for (std::size_t i = 0; i < bars.size(); ++i)
            bars[i] = {100.0, 101.0, 99.0, 100.0, 1.0, 60000 * static_cast<std::int64_t>(i + 1)};
        bars.back().high = 101.0 + exits;
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        CHECK(last_error().empty());
        CHECK(closed_trade_count() == exits + 1);
        CHECK(live_position_size() == 1.0);
        CHECK(report_trade_count() == static_cast<int>(closed_trade_count() + 1));
    }
    void on_source_bar(const Bar&) override {
        constexpr double na = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0)
            strategy_entry("L", true, na, na, exits + 2.0,
                           "entry payload wider than a string inline buffer");
        if (pine_bar_index() == 1) strategy_close("L", "first", 1.0);
        if (pine_bar_index() == 2) {
            for (std::size_t offset = exits; offset > 0; --offset) {
                strategy_exit(exit_name(offset), "L", 100.0 + offset, na, na, na, na,
                              100.0, "exit " + std::to_string(offset), 1.0);
            }
        }
    }
    void publish(double price = 100.0) {
        auto terminal = bars.back();
        terminal.close = price;
        (this->*access(PublishTag{}))(terminal);
    }
    std::uint64_t adapter_hash() {
        BrokerStateHashSink sink;
        adapter_.hash_state(sink);
        return sink.h;
    }
};

std::size_t peak_bytes = 0;
void record_bytes(std::size_t) {
    peak_bytes = std::max(peak_bytes, global_allocation::live_bytes);
}

bool same_double(double a, double b) {
    return std::memcmp(&a, &b, sizeof a) == 0;
}

void same_trade(const Trade& a, const Trade& b) {
    CHECK(a.entry_time == b.entry_time && a.exit_time == b.exit_time);
    CHECK(same_double(a.entry_price, b.entry_price));
    CHECK(same_double(a.exit_price, b.exit_price));
    CHECK(same_double(a.qty, b.qty));
    CHECK(same_double(a.pnl, b.pnl));
    CHECK(same_double(a.pnl_pct, b.pnl_pct));
    CHECK(a.is_long == b.is_long);
    CHECK(a.entry_bar_index == b.entry_bar_index && a.exit_bar_index == b.exit_bar_index);
    CHECK(a.entry_id == b.entry_id && a.exit_id == b.exit_id);
    CHECK(a.entry_comment == b.entry_comment && a.exit_comment == b.exit_comment);
    CHECK(a.exit_from_bracket == b.exit_from_bracket);
    CHECK(same_double(a.max_runup, b.max_runup));
    CHECK(same_double(a.max_drawdown, b.max_drawdown));
    CHECK(same_double(a.commission, b.commission));
    CHECK(a.entry_incarnation == b.entry_incarnation);
    CHECK(a.open_at_end == b.open_at_end && a.close_cause == b.close_cause);
}

void check_fills(const Host& actual, const Host& expected, std::size_t population) {
    if (actual.closed_trade_count() != population + 1
        || expected.closed_trade_count() != population + 1) {
        std::fprintf(stderr, "NOT COMPARED: expected %zu closes, got %zu and %zu\n",
                     population + 1, actual.closed_trade_count(), expected.closed_trade_count());
        ++failures;
        return;
    }
    // Derived from rule 10 (machine play); no TradingView reading
    // The partial close leaves one unit per limit and one to mark. The
    // last bar rises through the levels in the opposite order to the calls.
    const auto first = actual.closed_trade(0);
    CHECK(!first.exit_from_bracket && first.qty == 1.0 && first.exit_price == 100.0);
    CHECK(first.entry_time == actual.bars[1].timestamp && first.exit_time == actual.bars[2].timestamp);
    same_trade(first, expected.closed_trade(0)); // Derived from rule 15 (machine play); no TradingView reading
    for (std::size_t i = 1; i <= population; ++i) {
        const auto row = actual.closed_trade(i);
        CHECK(row.exit_from_bracket && row.entry_id == "L" && row.qty == 1.0);
        CHECK(row.entry_time == first.entry_time && row.exit_time == actual.bars[3].timestamp);
        CHECK(row.exit_id == Host::exit_name(i) && row.exit_price == 100.0 + i);
        same_trade(row, expected.closed_trade(i)); // Derived from rule 15 (machine play); no TradingView reading
    }
}

// TradingView displayed N before F, YR before XR and XT before YT.
// Each pair followed the fills. A fill at the open preceded the later one.
struct PairHost final : SourceHost {
    const char* first;
    const char* second;
    std::vector<std::string> fills;

    PairHost(const char* a, const char* b) : first(a), second(b) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override {
        const auto absent = na<double>();
        if (pine_bar_index() == 0) strategy_entry("entry", true, absent, absent, 3);
        if (pine_bar_index() != 1) return;
        strategy_exit(second, "entry", 102, absent, absent, absent, absent, 100, "", 1);
        strategy_exit(first, "entry", 101, absent, absent, absent, absent, 100, "", 1);
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.closed_trade_count) fills.push_back(event.request().label);
    }
};

void reported_pair(const char* first, const char* second, double open) {
    PairHost host(first, second);
    const Bar bars[]{{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60000},
                     {open, 103, 100, 102, 1, 120000}};
    host.run(bars, 3, "1", "1");
    if (!host.last_error().empty() || host.fills.size() != 2 || host.trade_count() != 2) {
        ++failures;
        std::fprintf(stderr, "NOT COMPARED: expected 2 fills and 2 closes, got %zu and %d: %s\n",
                     host.fills.size(), host.trade_count(), host.last_error().c_str());
        return;
    }
    CHECK(host.fills[0] == first && host.fills[1] == second);
    CHECK(host.get_report_trade(0).exit_id == first);
    CHECK(host.get_report_trade(1).exit_id == second);
}

void shown_again(std::size_t population) {
    Host actual(population);
    Host expected(population);
    actual.publish(); // the first time can take room that stays
    for (const double mark : {101.0, 99.0}) {
        peak_bytes = 0;
        global_allocation::live_bytes = 0;
        global_allocation::on_recorded = record_bytes;
        global_allocation::recording = true;
        actual.publish(mark);
        global_allocation::recording = false;
        global_allocation::on_recorded = nullptr;
        if (actual.report_trade_count() != static_cast<int>(population + 2)) {
            std::fprintf(stderr, "NOT COMPARED: expected %zu report rows, got %d\n",
                         population + 2, actual.report_trade_count());
            ++failures;
            return;
        }
        CHECK(actual.get_report_trade(static_cast<int>(population + 1)).exit_price == mark);
        // Derived from rule 1 (machine play); no TradingView reading
        check_fills(actual, expected, population);
        CHECK(actual.adapter_hash() == expected.adapter_hash());
        constexpr std::size_t kPublicationBytes = 2048;
        CHECK(peak_bytes <= kPublicationBytes);
        std::printf("closes=%zu mark=%g peak=%zu bound=%zu\n",
                    population, mark, peak_bytes, kPublicationBytes);
    }
}
}  // namespace

int main() {
    reported_pair("N", "F", 100);
    reported_pair("YR", "XR", 100);
    reported_pair("XT", "YT", 100);
    reported_pair("Open", "Later", 101);
    shown_again(3);
    shown_again(128);
    shown_again(2048);
    std::printf("%s same-bar closes (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
