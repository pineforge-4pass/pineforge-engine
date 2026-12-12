#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
using Phase = NativePathPhase;
constexpr double market = std::numeric_limits<double>::quiet_NaN();

struct Terms {
    double capital;
    bool on_close = false;
    double percent_fee = 0;
    double margin = 50;
    int slip = 0;
};

struct Reading {
    int bar;
    double position, equity;
};

class Book final : public source::PineStrategyHost {
public:
    using Script = void (*)(Book&, int);

    Book(Terms terms, int watch, Script script) : watch_(watch), script_(script) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = terms.capital;
        config.process_orders_on_close = terms.on_close;
        config.margin_long = config.margin_short = terms.margin;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = terms.percent_fee;
        config.slippage = terms.slip;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == watch_) {
            position = signed_position_size();
            equity = current_equity() + open_profit(bar.close);
            if (const auto point = current_execution_point())
                calculation = point->decision.coordinate.ordinal;
        }
        script_(*this, i);
    }

    double position = market, equity = market;
    std::uint64_t calculation = 0;

private:
    int watch_;
    Script script_;
};

// Keep the two boundaries in the sequence: both attempts at the close
// have Phase::Close, even when there is no script order between them.
// The phase names the end of a step's stretch. Where the stretch matters
// the row also gives how much of it was passed.
enum Kind { Order, Call, Refused, Calculate, OnClose };
struct Step {
    Kind kind;
    int bar;
    Phase phase;
    double price = 0;
    double closed = 0;
    double opened = 0;
    double passed = market;
};

Bar flat(double p) { return {p, p, p, p, 1, 0}; }

bool check(const char* name, Terms terms, Book::Script script, std::vector<Bar> bars,
           Reading want, std::initializer_list<Step> expected, double final_position) {
    Book book(terms, want.bar, script);
    int count = 0;
    for (auto& bar : bars) bar.timestamp = ++count * 60'000;
    book.run(bars.data(), count, "1", "1");
    if (book.last_run_status() || !book.last_error().empty()
        || book.script_bars_processed() != count || !book.calculation) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/%d, "
                     "calculation %d/1\n", name, book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), count,
                     int(book.calculation != 0));
        return false;
    }
    std::vector<Step> actual;
    const Step calculation{Calculate, want.bar, Phase::Close};
    bool seen = false;
    for (const auto& row : book.native_events(0)) {
        if (!seen && row.ordinal > book.calculation) {
            actual.push_back(calculation);
            seen = true;
        }
        if (row.driver && row.driver->coordinate.interval_index == want.bar
            && row.driver->coordinate.provenance == NativePriceProvenance::AfterCalculationClose)
            actual.push_back({OnClose, want.bar, Phase::Close});
        if (!row.command) continue;
        if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
            const bool call = fill->definition->origin == no::RequestOrigin::KernelLiquidation;
            actual.push_back({call ? Call : Order, fill->interval_index(), fill->cursor.point.path_phase,
                              fill->resolved_price, fill->closed_units, fill->opened_units,
                              fill->cursor.t});
        } else if (const auto* reject = std::get_if<no::MatchRejectedEvent>(&*row.command)) {
            const auto* flow = std::get_if<no::Transact>(&reject->request().intent);
            if (reject->definition->origin != no::RequestOrigin::KernelLiquidation
                || reject->reason != no::MatchRejectReason::InitialMargin || !flow) {
                std::fprintf(stderr, "%s FAIL: unexpected rejection at bar %d, origin %d reason %d\n",
                             name, reject->cursor.point.interval_index,
                             int(reject->definition->origin), int(reject->reason));
                return false;
            }
            const auto& point = reject->cursor.point;
            // A rejected buy has a requested quantity but no booked price.
            actual.push_back({Refused, point.interval_index, point.path_phase, 0, flow->signed_units,
                              0, reject->cursor.t});
        }
    }
    if (!seen) actual.push_back(calculation);
    if (book.position != want.position || book.equity != want.equity) {
        std::fprintf(stderr, "%s FAIL: at calculation position %.17g/%.17g equity %.17g/%.17g\n",
                     name, book.position, want.position, book.equity, want.equity);
        return false;
    }
    if (actual.size() != expected.size()) {
        std::fprintf(stderr, "%s FAIL: steps %zu/%zu, position %.17g/%.17g; "
                     "step details NOT COMPARED\n", name, actual.size(), expected.size(),
                     book.live_position_size(), final_position);
        return false;
    }
    std::size_t i = 0;
    for (const auto& step : expected) {
        const auto& got = actual[i++];
        if (got.kind != step.kind || got.bar != step.bar || got.phase != step.phase
            || got.price != step.price || got.closed != step.closed || got.opened != step.opened
            || (!std::isnan(step.passed) && got.passed != step.passed)) {
            constexpr const char* kinds[] = {"order", "call", "refusal", "calculation", "on-close"};
            std::fprintf(stderr, "%s FAIL: step %zu %s/%s bar %d/%d phase %d/%d price %.17g/%.17g "
                         "closed %.17g/%.17g opened %.17g/%.17g passed %.17g/%.17g\n",
                         name, i, kinds[got.kind], kinds[step.kind], got.bar, step.bar,
                         int(got.phase), int(step.phase), got.price, step.price,
                         got.closed, step.closed, got.opened, step.opened, got.passed, step.passed);
            return false;
        }
    }
    if (book.live_position_size() != final_position) {
        std::fprintf(stderr, "%s FAIL: final position %.17g/%.17g\n",
                     name, book.live_position_size(), final_position);
        return false;
    }
    return true;
}

void turn(Book& s, int i) {
    if (i == 0) s.strategy_entry("seed", false, market, market, 100);
    if (i == 1) s.strategy_entry("turn", true, market, 1000, 500);
}

const std::vector<Bar> turn_bars{flat(900), flat(900), {900, 1250, 890, 1100, 1, 0}};
constexpr Step seed{Order, 1, Phase::Open, 900, 0, -100};
constexpr Step reversal{Order, 2, Phase::High, 1000, 100, 500};
constexpr Step read_turn{Calculate, 2, Phase::Close};
// The call is due at the high and trades there, where the stretch to the
// close starts. Its receipt names the end of that stretch: derived from
// the rule, not measured.
constexpr Step call_at_high(double units) { return {Call, 2, Phase::Close, 1250, units, 0, 0}; }

bool turn_no_fee(const char* name) {
    // Derived from the rule; the shape of a recorded case: a stop turns a short inside the bar.
    // 500 * 1000 / 2 = 250000 fits 259630 at send. At the stop the loss
    // is 100 * (1000 - 900): e = 249630. Short 370 < 500, so sell one.
    // High: e = 249630 + 500 * 250 = 374630 > 312500; keep that unit.
    // fits: 499 * 625 = 311875 < 374630 and 749260 / 499 > 1250.
    // Close: 249630 + 250 + 499 * 100 = 299780.
    return check(name, {259630}, turn, turn_bars, {2, 499, 299780},
                 {seed, reversal, call_at_high(1), read_turn}, 499);
}

bool turn_percent_fee(const char* name) {
    // Derived from the rule; the shape of a recorded case: a turn pays both parts of a ticket.
    // At 0.1%, 259630 - 90 = 259540 funds 500 * 1000 / 2 = 250000.
    // At the stop e = 259540 - 100 * 100 - 100 = 249440. Short 560:
    // 4 * floor(560 / 500) = 4. Omitting the closing fee gives 460 (one);
    // taking the opening fee now gives 1060 (eight).
    // High: e = 249440 - 500 + 500 * 250 = 373940 > 312500.
    // fits: 496 * 625 = 310000 < 373940 and 747880 / 496 > 1250.
    // Close: 249440 - 500 + 4 * 250 - 5 + 496 * 100 = 299535.
    return check(name, {259630, false, .1}, turn, turn_bars, {2, 496, 299535},
                 {seed, reversal, call_at_high(4), read_turn}, 496);
}

bool funded_turn(const char* name) {
    // Derived from the rule; the shape of a recorded case: a turn with room at the stop.
    // At 1000, e = 261000 - 90 - 10000 - 100 = 250810 > 250000.
    // High: 250810 - 500 + 500 * 250 = 375310 > 500 * 625.
    // Close: 250810 - 500 + 500 * 100 = 300310 > 500 * 550.
    // No positive shortfall, hence no units to test or trade.
    return check(name, {261000, false, .1}, turn, turn_bars, {2, 500, 300310},
                 {seed, reversal, read_turn}, 500);
}

// Low first. The stop costs 20 * 100 / 2 = 1000 < 1005. At the high,
// 1005 + 20 * 10 = 1205 covers 20 * 55. Only the close is short.
const std::vector<Bar> stop_bars{flat(95), {95, 110, 93, 94, 1, 0}, flat(101)};
constexpr Step stop{Order, 1, Phase::High, 100, 0, 20};
constexpr Step read_close{Calculate, 1, Phase::Close};
constexpr Step sale{Call, 1, Phase::Close, 94, 4};
constexpr Step closing_batch{OnClose, 1, Phase::Close};
constexpr Reading before_sale{1, 20, 885};

void enter(Book& s, int i) {
    if (i == 0) s.strategy_entry("long", true, market, 100, 20);
}

void add_three(Book& s, int i) {
    enter(s, i);
    if (i == 1) s.strategy_order("add", true, 3);
}

void add_one(Book& s, int i) {
    enter(s, i);
    if (i == 1) s.strategy_order("add", true, 1);
}

void close_position(Book& s, int i) {
    enter(s, i);
    if (i == 1) s.strategy_close_all();
}

bool close_alone(const char* name) {
    // Derived from the rule; the shape of a recorded case: the close first calls the long.
    // At 94, e = 1005 - 20 * 6 = 885. Short 940 - 885 = 55:
    // 4 * floor(55 / 47) = 4. The script sees 20, then 16 * 47 = 752
    // fits 885 and 1770 / 16 > 94. The sale leaves 20 - 4 = 16.
    return check(name, {1005}, enter, stop_bars, before_sale, {stop, read_close, sale}, 16);
}

bool add_beside_call(const char* name) {
    // Measured on TradingView (2026-12-12): an order that adds, sent at
    // a close that also makes a call, is not filled.
    // At 94, e = 1005 - 120 = 885. Short 940 - 885 = 55 calls
    // 4 * floor(55 / 47) = 4; 16 * 47 < 885 and 1770 / 16 > 94.
    // The funds of the add count the units held: 23 * 47 = 1081 > 885.
    // What the call leaves has no room for it either: 19 * 47 = 893.
    return check(name, {1005}, add_three, stop_bars, before_sale, {stop, read_close, sale}, 16);
}

bool add_with_room(const char* name) {
    // Measured on TradingView (2026-12-12): the same add fills at the
    // next open when the close has room for all units.
    // At 108, e = 1005 + 20 * 8 = 1165 covers 21 * 54 = 1134.
    return check(name, {1005}, add_one, {flat(95), {95, 110, 93, 108, 1, 0}, flat(108)},
                 {1, 20, 1165}, {stop, read_close, {Order, 2, Phase::Open, 108, 0, 1}}, 21);
}

bool cancel_at_close(const char* name) {
    // Derived from the rule; the shape of a recorded case: cancellation puts the call last.
    // At 94, e = 1005 - 120 = 885. Both looks find 940 - 885 = 55:
    // 4 * floor(55 / 47) = 4. At 101, 1005 + 20 > 1010 would call
    // none. Sell three first: the 17 left fit the open, 17 * 101 / 2 =
    // 858.5 < 885. Then four: 1770 / 13 > 101. Recomputing after the
    // first sale also gives none.
    return check(name, {1005}, [](Book& s, int i) {
        enter(s, i);
        if (i == 1) {
            s.strategy_cancel_all();
            s.strategy_order("trim", false, 3);
        }
    }, stop_bars, before_sale, {stop, read_close, {Order, 2, Phase::Open, 101, 3},
                               {Call, 2, Phase::Open, 101, 4}}, 13);
}

bool close_at_open(const char* name) {
    // Derived from the rule; the shape of a recorded case: a full close keeps its size overnight.
    // At 94, e = 1005 - 120 = 885. Short 940 - 885 = 55 calls
    // 4 * floor(55 / 47) = 4; 16 * 47 < 885 and 1770 / 16 > 94.
    // At 101, selling the original 20 closes 16 and opens 4 short.
    // Their 4 * 101 / 2 = 202 fits 885 + 16 * 7 = 997.
    return check(name, {1005}, close_position, stop_bars, before_sale,
                 {stop, read_close, sale, {Order, 2, Phase::Open, 101, 16, -4}}, -4);
}

bool add_on_close(const char* name) {
    // Derived from the rule, not measured: the same add with orders filled on the close.
    // The call sells 4 at 94; 23 * 47 = 1081 and 19 * 47 = 893 are above 885.
    return check(name, {1005, true}, add_three, stop_bars, before_sale,
                 {stop, read_close, sale, closing_batch}, 16);
}

bool close_on_close(const char* name) {
    // Derived from the rule; the shape of a recorded case: a full close crosses zero at the close.
    // At 94, e = 1005 - 120 = 885. Short 940 - 885 = 55 calls
    // 4 * floor(55 / 47) = 4; 16 * 47 < 885 and 1770 / 16 > 94.
    // The script sells 20 at 94 after the call: 16 close, 4 open short.
    // Their 4 * 47 = 188 fits 885.
    return check(name, {1005, true}, close_position, stop_bars, before_sale,
                 {stop, read_close, sale, closing_batch, {Order, 1, Phase::Close, 94, 16, -4}}, -4);
}

// floor(1706 / 110) = floor(1706 / 107) = 15 short, sold at 110 - 3.
// First close and next open: 1706 - 45 = 1661 > 1650. Low first.
// High: 1706 - 15 * 7 = 1601, short 1710 - 1601 = 109 < 114.
// Buying one fails: 14 * 117 = 1638 > 1601 and 1601 / 14 < 117.
constexpr Terms slipped{1706, true, 0, 100, 3};
const std::vector<Bar> short_bars{flat(110), {110, 114, 109, 113, 1, 0}, flat(109)};
constexpr Step short_fill{Order, 0, Phase::Close, 107, 0, -15};
// The try at the high stands where the stretch to the close starts.
constexpr Step high_refusal{Refused, 1, Phase::Close, 0, 1, 0, 0};
constexpr Step close_refusal{Refused, 1, Phase::Close, 0, 1};

void sell(Book& s, int i) {
    if (i == 0) s.strategy_entry("short", false);
}

bool retry_after_buy(const char* name) {
    // Derived from the rule; the shape of a recorded case: a buy makes the retry fit.
    // Close: e = 1706 - 15 * 6 = 1616. Short 1695 - 1616 = 79 < 113
    // calls one. At 113 + 3 = 116, 14 * 116 = 1624 > 1616 and
    // 1616 / 14 < 116, though 14 * 115 = 1610 would fit.
    // The next look sends one again. Buy two: before booking their loss,
    // 1706 - 13 * 9 = 1589 > 13 * 116 = 1508, so that call stands.
    // Retry: 12 * 116 = 1392 < 1616 and 1616 / 12 > 116. The close
    // now has 1616 - 3 * 3 = 1607 > 12 * 113, leaving 12 short.
    return check(name, slipped, [](Book& s, int i) {
        sell(s, i);
        if (i == 1) s.strategy_order("cover", true, 2);
    }, short_bars, {1, -15, 1616},
       {short_fill, high_refusal, read_close, close_refusal, closing_batch,
        {Order, 1, Phase::Close, 116, 2}, {Call, 1, Phase::Close, 116, 1}}, -12);
}

bool retry_without_buy(const char* name) {
    // Derived from the rule; the shape of a recorded case: both slipped attempts fail.
    // At 113, e = 1706 - 15 * 6 = 1616. Each look is short
    // 1695 - 1616 = 79 < 113, calling one. Both tries leave
    // 14 * 116 = 1624 > 1616 and 1616 / 14 < 116.
    // At the next open 109 + 3 = 112: 14 * 112 = 1568 < 1616 and
    // 1616 / 14 > 112. Before the loss books, 1706 - 14 * 5 = 1636
    // covers 1568. The open itself would not call: 1706 - 30 > 1635.
    return check(name, slipped, sell, short_bars, {1, -15, 1616},
                 {short_fill, high_refusal, read_close, close_refusal, closing_batch,
                  close_refusal, {Call, 2, Phase::Open, 112, 1}}, -14);
}

bool final_leg(const char* name) {
    // Derived from the rule; the shape of a recorded case: a last-leg fill before a full close.
    // The low precedes activation at 102. Only the fall from 110 to 96
    // can fill the limit at 100. Both 20 * 51 and 20 * 50 fit 1025.
    // At 96, e = 1025 - 20 * 4 = 945. Short 960 - 945 = 15 < 48,
    // so sell one: 19 * 48 = 912 < 945 and 1890 / 19 > 96.
    // At 101 the sale of 20 closes 19 and opens one short, needing
    // 101 / 2 against 945 + 19 * 5 = 1040.
    return check(name, {1025}, [](Book& s, int i) {
        if (i == 0) s.strategy_entry("return", true, 100, 102, 20);
        if (i == 1) s.strategy_close_all();
    }, {flat(95), {95, 110, 93, 96, 1, 0}, flat(101)}, {1, 20, 945},
       {{Order, 1, Phase::Close, 100, 0, 20}, read_close, {Call, 1, Phase::Close, 96, 1},
        {Order, 2, Phase::Open, 101, 19, -1}}, -1);
}
} // namespace

int main(int argc, char** argv) {
    const struct Row {
        const char* name;
        bool (*run)(const char*);
    } rows[] = {
        {"turn_no_fee", turn_no_fee},
        {"turn_percent_fee", turn_percent_fee},
        {"funded_turn", funded_turn},
        {"close_alone", close_alone},
        {"add_beside_call", add_beside_call},
        {"add_with_room", add_with_room},
        {"cancel_at_close", cancel_at_close},
        {"close_at_open", close_at_open},
        {"add_on_close", add_on_close},
        {"close_on_close", close_on_close},
        {"retry_after_buy", retry_after_buy},
        {"retry_without_buy", retry_without_buy},
        {"final_leg", final_leg},
    };
    bool ran = false, ok = true;
    for (const auto& row : rows) {
        if (argc != 1 && (argc != 2 || std::strcmp(argv[1], row.name) != 0)) continue;
        ran = true;
        if (row.run(row.name)) std::printf("%s PASS\n", row.name);
        else ok = false;
    }
    if (!ran) {
        std::fprintf(stderr, "NOT COMPARED: expected no arguments or one known row, got %d: %s\n",
                     argc - 1, argc > 1 ? argv[1] : "");
        return 2;
    }
    return ok ? 0 : 1;
}
