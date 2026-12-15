#include "../src/native_execution_consumer.hpp"

#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
namespace orders = native_order;
using Phase = NativePathPhase;

struct Seen {
    double held;
    int trades;
};

// An execution may close several lots and open a remainder. Sales are
// negative. The phase names the destination of the stretch being walked.
struct Fill {
    int bar;
    Phase phase;
    double opened;
    double price;
    std::string comment;
    std::vector<double> closed{};
};

class Book final : public NativeStrategyHost {
public:
    using Script = void (*)(Book&, int);

    Book(double capital, Script script, double fee = 0, double tick = 1) : script_(script) {
        spec_.identity = {"close-look", 1};
        spec_.input_tf = spec_.script_tf = "1";
        spec_.tickerid = "AAA:XXX";
        spec_.timezone = "UTC";
        spec_.session = "24x7";
        spec_.initial_capital = capital;
        spec_.price_tick = tick;
        spec_.point_value = spec_.account_fx = 1;
        spec_.quantity_grid = 1;
        spec_.fee_kind = NativeFeeKind::CashPerExecution;
        spec_.fee_value = fee;
        spec_.event_retention = NativeEventRetention::Full;
        auto& model = spec_.margin.emplace();
        model.maintenance_long = model.maintenance_short = .5;
        model.check = NativeLiquidationCheck::PathAdverseExtremeMark;
        model.liquidation_comment = "Margin call";
    }

    void send(const char* name, double units, orders::Trigger trigger = orders::Market{}) {
        orders::Request request{orders::Transact{units}, name, name, trigger};
        request.fill_priority = orders::fill_point_priority(trigger, units > 0);
        accepted_ &= submit(request).status == orders::SubmitStatus::Accepted;
    }

    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        seen_.push_back({physical_position().signed_units, trade_count()});
        script_(*this, ctx.coordinate.interval_index);
    }

    void on_native_applied(const orders::ExecutionAppliedEvent& e,
                           const NativeDecisionContext&) override {
        auto& consumer = NativeExecutionConsumer::bound(*this);
        if (e.opened_units != 0 && !consumer.has_position_margin())
            consumer.set_position_margin(*this, {.5, 4}, e);
        Fill fill{e.interval_index(), e.cursor.point.path_phase, e.opened_units,
                  e.resolved_price, e.request().comment};
        for (std::size_t i = 0; i < e.closed_trade_count; ++i) {
            const auto trade = closed_trade(e.first_trade_index + i);
            fill.closed.push_back(trade.is_long ? -trade.qty : trade.qty);
            if (trade.exit_comment != fill.comment || trade.exit_price != fill.price
                || trade.exit_bar_index != fill.bar) {
                std::fprintf(stderr, "%s FAIL: trade %zu bar %d/%d price %g/%g comment '%s'/'%s'\n",
                             name_, e.first_trade_index + i, trade.exit_bar_index, fill.bar,
                             trade.exit_price, fill.price, trade.exit_comment.c_str(), fill.comment.c_str());
                trades_match_ = false;
            }
        }
        fills_.push_back(std::move(fill));
    }

    bool check(const char* name, std::vector<Bar> bars, const std::vector<Seen>& seen,
               const std::vector<Fill>& fills, std::vector<Bar> minutes = {}) {
        name_ = name;
        if (!minutes.empty()) {
            spec_.input_tf = spec_.script_tf = "2";
            IntrabarPath::lower_tf lower;
            lower.tf = "1";
            for (std::size_t i = 0; i < minutes.size(); ++i)
                minutes[i].timestamp = (i + 2) * 60'000;
            lower.bars = std::move(minutes);
            spec_.intrabar.value = std::move(lower);
        }
        int count = 0;
        const int period = spec_.intrabar.lower() ? 120'000 : 60'000;
        for (auto& bar : bars) bar.timestamp = ++count * period;
        const auto setup = configure_native(spec_);
        if (setup.status != NativeSetupStatus::Applied) {
            std::fprintf(stderr, "%s NOT COMPARED: setup %d/%d\n", name, int(setup.status),
                         int(NativeSetupStatus::Applied));
            return false;
        }
        run(bars.data(), count);
        if (last_run_status() || !last_error().empty() || !accepted_ || script_bars_processed() != count) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' accepted %d/1 bars %lld/%d\n",
                         name, last_run_status(), last_error().c_str(), int(accepted_),
                         static_cast<long long>(script_bars_processed()), count);
            return false;
        }
        if (fills_.size() != fills.size() || seen_.size() != seen.size()) {
            std::fprintf(stderr, "%s FAIL: fills %zu/%zu calculations %zu/%zu; details NOT COMPARED\n",
                         name, fills_.size(), fills.size(), seen_.size(), seen.size());
            return false;
        }
        for (std::size_t i = 0; i < fills.size(); ++i) {
            const auto& got = fills_[i];
            const auto& want = fills[i];
            if (got.bar != want.bar || got.phase != want.phase || got.opened != want.opened
                || got.price != want.price || got.comment != want.comment || got.closed != want.closed) {
                std::fprintf(stderr, "%s FAIL: fill %zu bar %d/%d phase %d/%d opened %g/%g "
                             "price %g/%g comment '%s'/'%s' closed", name, i, got.bar, want.bar,
                             int(got.phase), int(want.phase), got.opened, want.opened, got.price,
                             want.price, got.comment.c_str(), want.comment.c_str());
                for (double q : got.closed) std::fprintf(stderr, " %g", q);
                std::fprintf(stderr, " /");
                for (double q : want.closed) std::fprintf(stderr, " %g", q);
                std::fputc('\n', stderr);
                return false;
            }
        }
        for (std::size_t i = 0; i < seen.size(); ++i) {
            if (seen_[i].held != seen[i].held || seen_[i].trades != seen[i].trades) {
                std::fprintf(stderr, "%s FAIL: calculation %zu held %g/%g closed trades %d/%d\n",
                             name, i, seen_[i].held, seen[i].held, seen_[i].trades, seen[i].trades);
                return false;
            }
        }
        return trades_match_;
    }

private:
    NativeRunSpec spec_;
    Script script_;
    const char* name_ = nullptr;
    bool accepted_ = true;
    bool trades_match_ = true;
    std::vector<Seen> seen_;
    std::vector<Fill> fills_;
};

Bar flat(double p) { return {p, p, p, p, 1, 0}; }

void after_low(Book& b, int bar) {
    if (bar == 0) b.send("late", 10, orders::Stop{110});
}

void enter(Book& b, int bar) {
    if (bar == 0) b.send("long", 10);
}
} // namespace

int main() {
    constexpr auto open = Phase::Open, high = Phase::High, low = Phase::Low, close = Phase::Close;
    const std::vector<Bar> late{flat(100), {100, 111, 99, 100, 1, 0}, flat(102)};

    // M1. Recorded on TradingView, 2026-12-13. Only the close is short.
    // Derived, not measured: the low precedes the entry and 450 covers nine of ten.
    bool ok = Book(550, after_low).check("M1", late, {{0, 0}, {10, 0}, {6, 1}}, {
        {1, high, 10, 110, "late"}, {1, close, 0, 100, "Margin call", {-4}}});

    // M2. Derived, not measured: cancel the call and sell two. The new
    // call keeps its four units behind the sale at the next open.
    ok &= Book(550, [](Book& b, int bar) {
        after_low(b, bar);
        if (bar == 1) {
            b.cancel_all();
            b.send("sale", -2);
        }
    }).check("M2", late, {{0, 0}, {10, 0}, {4, 2}}, {
        {1, high, 10, 110, "late"}, {2, open, 0, 102, "sale", {-2}},
        {2, open, 0, 102, "Margin call", {-4}}});

    // M3. Recorded on TradingView, 2026-12-13. The high comes first.
    // The sale at the low precedes the calculation at the same price.
    // Derived, not measured: the deficit is less than one unit of margin.
    ok &= Book(500, enter).check("M3", {flat(100), flat(100), {100, 101, 96, 96, 1, 0}},
        {{0, 0}, {10, 0}, {9, 1}}, {
            {1, open, 10, 100, "long"}, {2, close, 0, 96, "Margin call", {-1}}});

    // M4. Recorded on TradingView, 2026-12-13. The first sale's own
    // fee leaves 442 against 450. Only the next point counts that fee.
    ok &= Book(502, enter, 30).check("M4", {flat(100), flat(100)}, {{0, 0}, {8, 2}}, {
        {1, open, 10, 100, "long"}, {1, low, 0, 100, "Margin call", {-1}},
        {1, high, 0, 100, "Margin call", {-1}}});

    // M5. Derived, not measured: the gap leaves 300 against 400, calling
    // eight. After the first lot, 320 against 360 calls four. Selling
    // seven from the second lot leaves only two for the next point.
    ok &= Book(500, [](Book& b, int bar) {
        if (bar == 0) {
            b.send("old", 1);
            b.send("new", 9);
        }
    }).check("M5", {flat(100), flat(100), {80, 82, 79, 80, 1, 0}}, {{0, 0}, {10, 0}, {0, 3}}, {
        {1, open, 1, 100, "old"}, {1, open, 9, 100, "new"},
        {2, low, 0, 80, "Margin call", {-1, -7}}, {2, high, 0, 79, "Margin call", {-2}}});

    // M6. Derived, not measured: the second stop leaves 546 against 612.
    // Both lots take profit before the high. Its look must drop the call.
    ok &= Book(540, [](Book& b, int bar) {
        if (bar == 0) {
            b.send("near", 6, orders::Stop{101});
            b.send("far", 6, orders::Stop{102});
            b.send("take", -12, orders::Limit{103});
        }
    }).check("M6", {flat(100), {100, 104, 90, 100, 1, 0}}, {{0, 0}, {0, 2}}, {
        {1, high, 6, 101, "near"}, {1, high, 6, 102, "far"},
        {1, high, 0, 103, "take", {-6, -6}}});

    // The first cut leaves nine longs needing 360 against 320. The
    // remaining cut and the opening both find cover. At the halt the
    // four units still due reduce the five shorts.
    // Derived from rule 17 and rule 21 (machine play); no TradingView reading
    ok &= Book(500, [](Book& b, int bar) {
        if (bar == 0) {
            b.send("first", 1);
            b.send("next", 9);
        }
        if (bar == 1) b.send("turn", -15);
    }).check("cut before turn", {flat(100), flat(100), {80, 82, 79, 80, 1, 0}},
        {{0, 0}, {10, 0}, {-1, 3}}, {
            {1, open, 1, 100, "first"}, {1, open, 9, 100, "next"},
            {2, open, -5, 80, "turn", {-1, -9}},
            {2, low, 0, 80, "Margin call", {4}}});

    // Derived from rule 17 and rule 21 (machine play); no TradingView reading
    // The first cut leaves one unit at .20. Its gain is zero, and the
    // .11 from the first lot has not posted. Exactly .10 covers it;
    // the next smaller balance counts one unit before the turn.
    const auto turn = [](Book& b, int bar) {
        if (bar == 0) b.send("first", 1);
        if (bar == 1) b.send("next", 1);
        if (bar == 2) b.send("turn", -3);
    };
    const std::vector<Bar> cents{flat(.09), flat(.09), flat(.20), flat(.20)};
    std::vector<Fill> cuts{{1, open, 1, .09, "first"}, {2, open, 1, .20, "next"},
                           {3, open, -1, .20, "turn", {-1, -1}}};
    ok &= Book(.10, turn, 0, .01).check("remaining cost at cover", cents,
        {{0, 0}, {1, 0}, {2, 0}, {-1, 2}}, cuts);
    cuts.push_back({3, low, 0, .20, "Margin call", {1}});
    ok &= Book(std::nextafter(.10, 0.0), turn, 0, .01).check("remaining cost below cover",
        cents, {{0, 0}, {1, 0}, {2, 0}, {0, 3}}, cuts);

    // The first minute closes at 100 with 50 missing. Its four units
    // must trade at the next open before that price can resize the call.
    // Derived from rule 1, rule 2 and rule 21 (machine play); no TradingView reading
    ok &= Book(550, after_low).check("smaller close", {flat(100), {100, 111, 99, 104, 2, 0}},
        {{0, 0}, {6, 1}}, {
            {1, high, 10, 110, "late"}, {1, open, 0, 104, "Margin call", {-4}}},
        {flat(100), flat(100), {100, 111, 99, 100, 1, 0}, flat(104)});
    return ok ? 0 : 1;
}
