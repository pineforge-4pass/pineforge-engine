// A minute feed covers the chart. The 15-second history begins on the
// second chart bar and the 5-second history on the third. Their prices
// differ even where their times overlap, so the source of a close is visible.
//
// Derived, not measured: no TradingView recording pins the values below.
// They follow from the feed rule declared with
// strategy_set_aux_security_feed_at in pineforge.h: each feed is strictly
// finer than the one before and divides its period; a plain lower timeframe
// request reads the coarsest feed that divides its period; lookahead,
// Heikin-Ashi, arrays and timeframes chosen per bar keep the first feed.
#include <pineforge/pineforge.h>
#include <pineforge/aux_finer_feed.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

extern "C" int check_aux_security_feed_slots(pf_strategy_t);

namespace {
using namespace pineforge;
using Bars = std::vector<Bar>;
using Closes = std::vector<std::pair<std::int64_t, double>>;

constexpr int chart_seconds = 15 * 60;
constexpr int chart_count = 5;

Bars file(int step, int first_chart_bar, double start) {
    Bars bars;
    for (int t = first_chart_bar * chart_seconds; t < chart_count * chart_seconds; t += step) {
        const double price = start + bars.size();
        bars.push_back({price, price + 1, price - 1, price, 1,
                        (chart_seconds + t) * 1000LL});
    }
    return bars;
}

const Bars chart = file(chart_seconds, 0, 42);
const Bars minutes = file(60, 0, 101);
const Bars early = file(15, 1, 201);
const Bars late = file(5, 2, 501);

Closes closes(const Bars& bars, std::size_t group = 1) {
    Closes result;
    for (std::size_t i = 0; i < bars.size(); i += group)
        result.emplace_back(bars[i].timestamp, bars.at(i + group - 1).close);
    return result;
}

class Script : public source::PineStrategyHost {
public:
    explicit Script(bool request_five = true) : five_(request_five) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_broker_state_hash_recording(true);
        assert(set_aux_security_feed(minutes.data(), static_cast<int>(minutes.size()), "1"));
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1", input_tf_, false);
        register_security_eval(1, "15S", input_tf_, false);
        if (five_) register_security_eval(2, "5S", input_tf_, false);
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) values.at(id).emplace_back(bar.timestamp, bar.close);
    }

    void on_source_bar(const Bar&) override {
        const auto i = seen.size();
        seen.push_back({values[0].size(), values[1].size(), values[2].size()});
        if (i == 2 && !values[0].empty()) strategy_entry("long", true);
        if (i == 3) strategy_close("long");
    }

    void second(const Bars& bars, const char* tf) {
        assert(set_aux_security_finer_feed(bars.data(), static_cast<int>(bars.size()), tf));
    }

    void set(int slot, const Bars& bars, const char* tf) {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_AT_V1
        assert(strategy_set_aux_security_feed_at(this, slot,
            reinterpret_cast<const pf_bar_t*>(bars.data()), static_cast<int>(bars.size()), tf) == 0);
#else
        // The previous API can only replace the finer file. Keep the
        // finest one so the 5S request still has bars.
        second(bars, tf);
#endif
    }

    void play() {
        run(chart.data(), chart_count, "15", "15");
    }

    void check_run() const {
        assert(last_error().empty());
        assert(seen.size() == chart.size());
        assert(hashes().size() == chart.size());
        assert(values[0] == closes(minutes));
        assert(closed_trade_count() == 1);
        const Trade trade = closed_trade(0);
        assert(trade.entry_price == chart[3].open && trade.exit_price == chart[4].open);
        assert(trade.is_long && trade.qty == 1);
    }

    const std::vector<std::uint64_t>& hashes() const { return broker_state_hashes_; }
    std::array<Closes, 9> values;
    std::vector<std::array<std::size_t, 3>> seen;

private:
    bool five_;
};

class MixedRequests final : public Script {
    void configure_security_evaluators() override {
        Script::configure_security_evaluators();
        register_security_eval(3, "30S", input_tf_, false);
        register_security_eval(4, "10S", input_tf_, false);
        register_security_eval(5, "15S", input_tf_, true);
        register_security_eval(6, "15S", input_tf_, false, false, true);
        register_security_eval(7, "15S", input_tf_, false);
        mark_security_series_selected(7);
        register_security_lower_tf_eval(8, "15S", input_tf_);
    }
};

void own_histories() {
    MixedRequests script;
    script.second(early, "15S");
    script.set(2, late, "5S");
    script.play();
    script.check_run();
    if (script.values[1].size() != early.size()) {
        std::cerr << "FAIL 15S history: closes NOT COMPARED: got " << script.values[1].size()
                  << " bars, expected " << early.size() << "; first stamp "
                  << (script.values[1].empty() ? -1 : script.values[1].front().first)
                  << ", expected " << early.front().timestamp << '\n';
    }
    assert(script.values[1] == closes(early));
    assert(script.values[2] == closes(late));
    // Both files divide 30S. Only the late file divides 10S.
    assert(script.values[3] == closes(early, 2));
    assert(script.values[4] == closes(late, 2));
    // Lookahead, transformed bars and per-bar choices have no 15S bars
    // on the minute path. Arrays still subdivide the minute bars.
    assert(script.values[5].empty() && script.values[6].empty() && script.values[7].empty());
    assert(script.values[8].size() == minutes.size() * 4);
    assert(script.values[8].front().first == minutes.front().timestamp);
    for (std::size_t i = 0; i < chart.size(); ++i) {
        assert(script.seen[i][0] == (i + 1) * 15);
        assert(script.seen[i][1] == i * 60);
        assert(script.seen[i][2] == (i ? (i - 1) * 180 : 0));
    }
}

void check_same_result(const Script& a, const Script& b) {
    a.check_run();
    b.check_run();
    assert(a.values == b.values && a.seen == b.seen);
    const auto left = a.closed_trade(0);
    const auto right = b.closed_trade(0);
    assert(left.entry_time == right.entry_time && left.exit_time == right.exit_time);
    assert(left.entry_id == right.entry_id && left.exit_id == right.exit_id);
    assert(left.pnl == right.pnl && left.commission == right.commission);
    assert(left.max_runup == right.max_runup && left.max_drawdown == right.max_drawdown);
}

void legacy_inputs() {
    Script one, cleared;
    one.play();
    cleared.set(1, early, "15S");
    cleared.set(2, late, "5S");
    assert(strategy_set_aux_security_finer_feed(&cleared, nullptr, 0, nullptr) == 0);
    cleared.play();
    check_same_result(one, cleared);
    assert(one.values[1].empty() && one.values[2].empty());
    assert(one.hashes() == cleared.hashes());
    assert(one.broker_state_hash() == cleared.broker_state_hash());

    Script two, indexed;
    two.second(late, "5S");
    two.play();
    indexed.set(1, late, "5S");
    indexed.play();
    check_same_result(two, indexed);
    assert(two.values[1] == closes(late, 3));
    assert(two.values[2] == closes(late));
    assert(two.hashes() == indexed.hashes());
    assert(two.broker_state_hash() == indexed.broker_state_hash());
    for (const Script* run : {&one, &two}) {
        const auto trade = run->closed_trade(0);
        std::cout << "control closes " << run->values[0].size() << ' '
                  << run->values[1].size() << ' ' << run->values[2].size()
                  << " trade " << trade.entry_time << ' ' << trade.entry_price
                  << ' ' << trade.exit_time << ' ' << trade.exit_price
                  << ' ' << trade.qty << ' ' << trade.pnl << " hashes";
        for (auto hash : run->hashes()) std::cout << ' ' << hash;
        std::cout << " final " << run->broker_state_hash() << std::endl;
    }
}

// No 5S site. Appending its file adds exactly its slot term to each hash,
// including the terminal hash taken after the scheduler releases the slices.
void unused_file() {
    Script two(false), three(false);
    two.second(early, "15S");
    three.second(early, "15S");
    three.set(2, late, "5S");
    two.play();
    three.play();
    check_same_result(two, three);
    assert(two.values[1] == closes(early));

    AuxFinerFeed extra;
    assert(extra.install(late.data(), static_cast<int>(late.size()), "5S")
           == AuxFinerFeed::Refusal::none);
    assert(extra.prepare_ranges(chart.data(), chart_count, "15", "15S")
           == AuxFinerFeed::Refusal::none);
    const auto with_extra = [&](std::uint64_t old) {
        BrokerStateHashSink sink;
        sink.h = old;
        sink.u(2);
        sink.s("5S");
        sink.u(extra.digest());
        return sink.h;
    };
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (i + 1 == chart.size()) extra.clear_ranges();
        assert(three.hashes()[i] == with_extra(two.hashes()[i]));
    }
    assert(three.broker_state_hash() == with_extra(two.broker_state_hash()));
}

void adjacent_refusal(const char* tf, const char* reason) {
    Script script;
    script.second(early, "15S");
    // Both periods divide a minute. Only the immediately preceding file
    // can rule them out.
    script.set(2, late, tf);
    script.play();
    assert(script.seen.empty());
    assert(std::string(strategy_get_last_error_code(&script)) == "security_feed_refused");
    assert(std::string(strategy_get_last_error_args(&script))
           == std::string("{\"reason\":\"") + reason + "\"}");
}

}  // namespace

int main() {
    legacy_inputs();
    own_histories();
    unused_file();
    adjacent_refusal("15S", "aux_feed_not_finer");
    adjacent_refusal("10S", "aux_feed_not_divisor");
    Script host;
    return check_aux_security_feed_slots(&host);
}
