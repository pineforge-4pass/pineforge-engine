// A price moves one tick a bar up to a limit of the account or a trail and
// past it. The bars before the limit take the short way, and nothing in the
// run may differ from the run that walks every bar.
#include "../src/native_execution_consumer.hpp"
#include "native_event_rows_fixture.hpp"
#include "order_link_replay.hpp"

#include <pineforge/order_action.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using order_action::TradeWork;
using Words = std::vector<std::uint64_t>;

enum class Edge { Trail, Drawdown, Margin, DayLoss };
constexpr double absent = std::numeric_limits<double>::quiet_NaN();
constexpr int steps = 140, turn = 20;

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

void numbers(Words& words, std::initializer_list<double> values) {
    for (double value : values) {
        std::uint64_t bits;
        std::memcpy(&bits, &value, sizeof bits);
        words.push_back(bits);
    }
}

// The lot opens at 100 on a tick of 0.25, with a capital of 1000.
class Held final : public source::PineStrategyHost {
public:
    Held(Edge edge, bool buy, bool quick) : edge_(edge), buy_(buy) {
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.margin_long = config.margin_short = 50;
        configure_pine_strategy(config);
        if (edge == Edge::Drawdown) set_pine_risk_max_drawdown(8, false);
        if (edge == Edge::DayLoss) set_pine_risk_max_intraday_loss(8, false);
        fixture_retain_all_events();
        set_broker_state_hash_recording(true);
        NativeExecutionConsumer::bound(*this).set_quiet_point_match(quick);
    }

    double units() const {
        return edge_ == Edge::Trail ? 1 : edge_ == Edge::DayLoss ? 2 : edge_ == Edge::Drawdown ? 4 : 15;
    }

    // The first step at which a trade closes that the script did not ask for.
    //   Trail     starts three points away, rides eight ticks behind the best
    //             price of five points (step 20) and meets it at three again.
    //   Drawdown  is read when a fill closes units. One of four units is cut
    //             at step 7: 4 * 1.75 = 7 is below 8. The next cut is at step
    //             12: 1.75 + 3 * 3 = 10.75. It fills on the bar of step 13.
    //   Margin    Fifteen units need half their value. The long holds 501.25
    //             against 500.625 at 66.75 and 497.5 against 498.75 at 66.5
    //             (step 134). The short holds 835 against 832.5 at 111 and
    //             831.25 against 834.375 at 111.25 (step 45).
    //   DayLoss   2 * 3.75 = 7.5 is below 8 and 2 * 4 = 8 reaches it.
    int expected() const {
        switch (edge_) {
        case Edge::Trail: return 28;
        case Edge::Drawdown: return 13;
        case Edge::Margin: return buy_ ? 134 : 45;
        case Edge::DayLoss: return 16;
        }
        return 0;
    }

    void on_source_bar(const Bar&) override {
        const int step = pine_bar_index() - 1;
        if (!reached && !work.rounds) quiet = step;
        work = {};
        if (step < 0) strategy_entry("held", buy_, absent, absent, units());
        if (!step && edge_ == Edge::Trail)
            strategy_exit("ride", "held", absent, absent, absent, 8, buy_ ? 103 : 97);
        const bool cuts = edge_ == Edge::Drawdown;
        if (cuts && (step == 7 || step == 12)) strategy_close("held", {}, 1);
        const std::size_t own = cuts ? (step > 7) + (step > 12) : 0;
        if (!reached && closed_trade_count() > own) reached = step;
    }

    // Read after the settlement of the bar, with the last orders of its
    // calculation. Compare bits, so a signed zero counts as a difference.
    std::uint64_t broker_state_hash_projection() const override {
        const auto hash = source::PineStrategyHost::broker_state_hash_projection();
        const auto& run = source::OrderLinkTest::active(link_);
        const auto& account = run.account.state();
        const auto e = equity_extremes();
        Words row{hash, native_continuation_hash(), run.machine.state().tick,
                  account.lots.size(), trades_.size(), equity_curve_.size()};
        numbers(row, {min_equity_, max_equity_, e.runup, e.drawdown, e.runup_pct, e.drawdown_pct,
                      run.machine.state().here, account.last, account.gain, account.loss});
        for (const auto& lot : account.lots) {
            row.push_back(static_cast<std::uint64_t>(lot.steps));
            numbers(row, {lot.price, lot.best, lot.worst, lot.run_up_percent, lot.drawdown_percent});
        }
        for (const auto& lot : pyramid_entries_)
            numbers(row, {lot.price, lot.qty, lot.max_runup, lot.max_drawdown,
                          lot.sampled_max_runup_pct, lot.sampled_max_drawdown_pct});
        for (const auto& trade : trades_) {
            row.push_back(trade.exit_time);
            row.push_back(trade.exit_bar_index);
            numbers(row, {trade.entry_price, trade.exit_price, trade.qty, trade.pnl, trade.pnl_pct,
                          trade.max_runup, trade.max_drawdown, trade.sampled_max_runup_pct,
                          trade.sampled_max_drawdown_pct, trade.cumulative_pnl});
            names.push_back(trade.exit_id + '\n' + trade.exit_comment);
        }
        if (!equity_curve_.empty())
            numbers(row, {equity_curve_.back().equity, equity_curve_.back().open_profit});
        frames.push_back(std::move(row));
        return hash;
    }

    mutable std::vector<Words> frames;
    mutable std::vector<std::string> names;
    TradeWork work;
    int quiet = -1;  // the last step up to the edge that needed no round
    int reached = 0; // the step that shows the trade of the edge

private:
    Edge edge_;
    bool buy_;
};

// The shift puts every price of the feed between two ticks: 0.12 is nearer
// to the tick below, 0.13 to the one above.
void compare(Edge edge, bool buy, double shift) {
    // A trail needs a gain first and then the way back, the others a loss.
    const double way = (edge == Edge::Trail) == buy ? 0.25 : -0.25;
    const auto level = [&](int step) {
        if (edge == Edge::Trail && step > turn) step = 2 * turn - step;
        return 100 + way * step + shift;
    };
    std::vector<Bar> bars;
    for (int i = -1; i <= steps; ++i) {
        const double open = level(std::max(0, i - 1)), close = level(std::max(0, i));
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        1736121600000LL + (i + 1) * 60000});
    }
    Held quick(edge, buy, true), full(edge, buy, false);
    for (auto* host : {&quick, &full}) {
        struct Borrowed {
            TradeWork* before;
            ~Borrowed() { TradeWork::active = before; }
        } borrowed{std::exchange(TradeWork::active, &host->work)};
        host->run(bars.data(), static_cast<int>(bars.size()));
    }
    std::printf("edge %d, buy %d, shift %.2f: reached at step %d, last quiet step %d\n",
                static_cast<int>(edge), buy, shift, full.reached, quick.quiet);
    if (!quick.last_error().empty() || !full.last_error().empty()
        || quick.frames.size() < bars.size() || quick.frames.size() != full.frames.size()) {
        std::fprintf(stderr, "NOT COMPARED: frames %zu/%zu of %zu, errors [%s]/[%s]\n",
                     quick.frames.size(), full.frames.size(), bars.size(),
                     quick.last_error().c_str(), full.last_error().c_str());
        throw std::runtime_error("incomplete comparison");
    }
    for (std::size_t i = 0; i < quick.frames.size(); ++i) {
        if (quick.frames[i] == full.frames[i]) continue;
        std::fprintf(stderr, "FAIL: the ways differ first at recorded row %zu\n", i);
        throw std::runtime_error("bar values diverged");
    }
    const auto events = event_rows::record(quick.native_events(0));
    const auto walked = event_rows::record(full.native_events(0));
    require(quick.names == full.names && events.rows == walked.rows && events.digest == walked.digest,
            "trade labels or events diverged");
    require(full.reached > 0, "the edge was not reached");
    // The first quote past the limit can trade there or at the next opening.
    const int at = full.expected();
    if (!shift) require(full.reached == at || full.reached == at + 1, "the edge lies at another step");
    // Only a library built with assertions counts rounds. Without the count
    // every step of the walk looks quiet as well.
    if (full.quiet == full.reached) return;
    require(full.quiet < 0, "the walk left out a round");
    require(shift ? quick.quiet > 0 : quick.quiet == at - 1, "one tick before the edge was not quiet");
}
} // namespace

int main() try {
    for (Edge edge : {Edge::Trail, Edge::Drawdown, Edge::Margin, Edge::DayLoss})
        for (bool buy : {true, false})
            for (double shift : {0.0, 0.12, 0.13}) compare(edge, buy, shift);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL test_quiet_bar_edges: %s\n", error.what());
    return 1;
}
