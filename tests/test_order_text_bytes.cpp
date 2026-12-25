// SPDX-License-Identifier: Apache-2.0
#include "order_link_replay.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using order_machine::storage::Text;
constexpr int n = 32768;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

// Fixed widths, including across the two sample boundaries.
std::string name(int i) { return "lot" + std::to_string(100000 + i); }
std::string comment(int i) { return "note" + std::to_string(100000 + i); }

struct Orders final : source::PineStrategyHost {
    const int last; // the bar that sends nothing any more
    int opened = 0, flat = 0;
    order_machine::storage::Shared lookup;

    explicit Orders(int count) : last(2 * count) {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    auto& active() const { return source::OrderLinkTest::active(link_); }

    void on_source_bar(const Bar&) override {
        auto& r = active();
        const int bar = pine_bar_index();
        if (!bar) {
            // Leave just the separate comment references in note_pool.
            // Give the other three empty tables their own backing before
            // the first call.
            const auto notes = r.window(r.windows.note_window_bytes / 2);
            lookup = r.window(r.windows.note_window_bytes / 2);
            r.notes.records = decltype(r.notes.records)(notes);
            r.note_numbers = decltype(r.note_numbers)(notes);
            r.text_numbers = decltype(r.text_numbers)(lookup);
        }
        const auto& state = r.machine.state();
        const int i = bar / 2;
        if (bar % 2) {
            if (state.lots.size() == 1 && state.lots.front().id == name(i)) ++opened;
            strategy_close(name(i), comment(i));
        } else {
            if (state.lots.empty() && state.orders.empty() && state.cover.empty()
                && r.account.state().lots.empty()) ++flat;
            if (bar != last) strategy_entry(name(i), true, absent, absent, 1, comment(i));
        }
    }
};

struct Sample {
    std::uint64_t names, references;
};

bool measure(int count, Sample& sample) {
    std::vector<Bar> bars;
    for (int i = 0; i <= 2 * count; ++i)
        bars.push_back({100, 101, 99, 100, 1, (i + 1) * 60000LL});
    Orders host(count);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    if (host.last_run_status() || !host.last_error().empty() || host.trade_count() != count
        || host.opened != count || host.flat != count + 1 || !host.lookup) {
        std::cerr << "NOT COMPARED: status " << host.last_run_status() << "/0 error '"
                  << host.last_error() << "'/'' trades " << host.trade_count() << '/' << count
                  << " opened " << host.opened << '/' << count << " flat " << host.flat << '/'
                  << count + 1 << " lookup " << bool(host.lookup) << "/1\n";
        return false;
    }
    auto& r = host.active();
    const auto& state = r.machine.state();
    const auto expected = static_cast<std::size_t>(count);
    // expectation corrected: one comment for each closed lot -> at most as many as come between
    // two looks for free ones, because "Names and comments that no order, call, exit or lot uses
    // any more give their rows and letters back too" (docs/pages/memory-management.md).
    const auto most = r.least_words + 1;
    if (state.seen.size() != expected || state.seen_at.size() != expected
        || r.texts.size() < 2 || r.texts.size() > most || !r.texts.at(0).empty()) {
        std::cerr << "NOT COMPARED: names " << state.seen.size() << '/' << count
                  << " indexed " << state.seen_at.size() << '/' << count
                  << " comments " << r.texts.size() << "/2 to " << most
                  << " empty at zero " << (r.texts.size() && r.texts.at(0).empty()) << "/1\n";
        return false;
    }
    // expectation corrected: the lookup of the comments goes to the file -> it need not, for the
    // same reason.
    if (!state.seen.pool()->usage().spilled) {
        std::cerr << "NOT COMPARED: name pool spilled 0/1\n";
        return false;
    }
    // expectation corrected: comment i has number i + 1 -> no number, for the same reason. A name
    // keeps its place.
    for (int i : {0, count / 2, count - 1}) {
        if (state.seen[i] != name(i)) {
            std::cerr << "NOT COMPARED: name " << state.seen[i] << '/' << name(i) << '\n';
            return false;
        }
    }
    // Active first-name rows (the key bytes are shared with seen_at).
    // A zero-byte allocation also counts old extents and spilled bytes.
    sample = {state.seen.size() * sizeof(Text), r.note_pool->allocate(0)};
    std::cout << "orders=" << count << " name_rows=" << sample.names
              << " name_pool=" << state.seen.pool()->allocate(0)
              << " comment_rows=" << sample.references
              << " comment_lookup=" << host.lookup->allocate(0) << '\n';
    return true;
}

// The same orders in a live run on single trades, two for each bar. The first of them fills what
// waits. Once a fill has been told, nobody asks any more whose order it was, and its comment goes
// like those of the other run.
// Red before: with 1,000 fills the run still named the order of each of them at the end.
int live(int count) {
    Orders host(count);
    const Bar warmup{100, 101, 99, 100, 1, 60000};
    bool fed = host.stream_begin(&warmup, 1, "1", "1");
    std::uint64_t trade = 0;
    for (int bar = 1; bar <= 2 * count + 1; ++bar)
        for (int part = 0; part < 2; ++part)
            fed = fed && host.stream_push_tick({(bar + 1) * 60000LL + part, ++trade, 100, 1});
    if (!fed || !host.last_error().empty() || host.trade_count() != count || host.opened != count
        || host.flat != count + 1) {
        std::cerr << "NOT COMPARED: live run fed " << fed << "/1 error '" << host.last_error()
                  << "'/'' trades " << host.trade_count() << '/' << count << " opened " << host.opened
                  << '/' << count << " flat " << host.flat << '/' << count + 1 << '\n';
        return 2;
    }
    const auto& r = host.active();
    std::size_t named = 0;
    r.machine.visit_senders([&](const auto&) { ++named; });
    const auto most = r.least_words + 1;
    std::cout << "live fills=" << 2 * count << " named=" << named << " comments=" << r.texts.size() << '\n';
    if (named < 10 && r.texts.size() <= most) return 0;
    std::cerr << "FAIL: behind " << 2 * count << " fills of a live run " << named
              << " orders are still named, and " << r.texts.size() << " comments of at most " << most << '\n';
    return 1;
}
} // namespace

int main() {
    if (const int failed = live(500)) return failed;
    Sample a{}, b{};
    if (!measure(n, a) || !measure(2 * n, b)) return 2;
    // First appearances still decide rank after a complete close.
    // A second table of references is not needed to preserve text identity.
    if (b.references == a.references) {
        std::cout << "PASS: flat comment references\n";
        return 0;
    }
    // Reference bytes grow in step with the name rows (one first block aside).
    if (a.references && b.references > a.references && 2 * (b.references - a.references) >= a.references
        && b.names == 2 * a.names) {
        std::cerr << "FAIL: doubled comment references and first-name rows\n";
        return 1;
    }
    std::cerr << "FAIL: comment reference bytes " << b.references << '/' << a.references << '\n';
    return 3;
}
