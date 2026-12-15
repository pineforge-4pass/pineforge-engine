#include <orders/closes.hpp>
#include <orders/entries.hpp>
#include <orders/plain.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace {
namespace om = pineforge::order_machine;
namespace orders = pine::orders;
using pineforge::Bar;
using om::Side;
using Phase = pineforge::NativePathPhase;
constexpr double market = std::numeric_limits<double>::quiet_NaN();

struct Terms {
    double capital;
    bool on_close = false;
    double percent_fee = 0;
    double margin = 50;
    int slip = 0;
    double fee_per_unit = 0;
};

struct Reading {
    int bar;
    double position, equity;
};

// Keep the two boundaries in the sequence: both attempts at the close
// have Phase::Close, even when there is no script order between them.
// The phase names the point or the stretch. Where the stretch matters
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

// A native driver ordinal covers the whole bar. Observe the walk itself:
// it delivers refusals too, and the account looks between closing rounds.
class Book final : public om::Host, public om::Money {
public:
    using Script = void (*)(Book&, int);

    Book(Terms terms, int watch, Script script)
        : market_{1, 1, double(terms.slip)},
          account_(market_, {terms.capital, 1, terms.margin / 100, terms.margin / 100,
                             terms.fee_per_unit ? om::Terms::PerUnit : om::Terms::Percent,
                             terms.fee_per_unit ? terms.fee_per_unit : terms.percent_fee}),
          machine_(market_, order_words::lot_rank, this),
          walk_(machine_, {false, false, terms.on_close}, *this),
          watch_(watch), script_(script) {
        settings_.slippage = terms.slip;
        settings_.size_kind = orders::SizeKind::PercentOfEquity;
        settings_.size = 100;
        settings_.fee_kind = terms.fee_per_unit ? orders::FeeKind::PerUnit : orders::FeeKind::Percent;
        settings_.fee = terms.fee_per_unit ? terms.fee_per_unit : terms.percent_fee;
    }

    void play(const Bar& bar) {
        ++bar_;
        looks_after_script_ = 0;
        calculated_ = false;
        phase_ = destination_ = Phase::Open;
        from_ = to_ = bar.open;
        walk_.open(bar.open);
        const bool low_first = bar.open - bar.low <= bar.high - bar.open;
        move(low_first ? Phase::Low : Phase::High, low_first ? bar.low : bar.high);
        move(low_first ? Phase::High : Phase::Low, low_first ? bar.high : bar.low);
        move(Phase::Close, bar.close);
    }

    void entry(const orders::OrderCall& call) { orders::entry(machine_, settings_, at_, call); }
    void order(const orders::OrderCall& call) { orders::order(machine_, settings_, at_, call); }
    void close(const orders::CloseCall& call) { orders::close(machine_, settings_, at_, call); }
    void close_all() { orders::close_all(machine_, settings_, at_, {}); }
    void cancel_all() { orders::cancel_all(machine_); }
    double live_position_size() const { return double(machine_.held()); }

    std::vector<Step> actual;
    double position = market, equity = market;
    int calculations = 0;
    bool unexpected_refusal = false;

private:
    om::Market market_;
    om::Account account_;
    orders::Desk machine_;
    om::Run walk_;
    orders::Settings settings_{1, 1, 1};
    orders::Moment at_{};
    int watch_;
    Script script_;
    bool calculated_ = false;
    int looks_after_script_ = 0;
    int bar_ = -1;
    Phase phase_ = Phase::None;
    Phase destination_ = Phase::None;
    double from_ = 0, to_ = 0;
    om::Steps requested_ = 0;

    void move(Phase phase, double price) {
        destination_ = phase;
        from_ = to_;
        to_ = price;
        if (phase == Phase::Close) walk_.close(price);
        else walk_.move(price, phase);
    }

    // Replies still belong to the point until the walk starts the stretch.
    void leaving(Phase phase) override { phase_ = phase; }

    std::string margin_call_id(om::Ticket number) const override {
        return "Margin call " + std::to_string(number);
    }
    om::Allowed asked(const om::Asked& call) override { return account_.asked(call); }
    om::Due booked(const om::Booked& lot, om::Steps waiting) override {
        return account_.booked(lot, waiting);
    }
    om::Due look(double price, om::Steps waiting) override {
        const auto due = account_.look(price, waiting);
        // The first look after the script sends the next call. The
        // second belongs to on_close, just before Run delivers its fills.
        if (calculated_ && ++looks_after_script_ == 2) {
            if (bar_ == watch_) actual.push_back({OnClose, bar_, phase_});
        } else {
            requested_ = due.steps;
        }
        return due;
    }
    bool passed(double) override { return false; }
    void calculate(double price, bool closing) override {
        ++calculations;
        calculated_ = true;
        at_ = {price, account_.equity(price), 1, closing};
        if (bar_ == watch_) {
            position = live_position_size();
            equity = at_.equity;
            actual.push_back({Calculate, bar_, phase_});
        }
        script_(*this, bar_);
    }
    void filled(const om::Fill& fill) override {
        const double t = from_ == to_ ? 0 : (machine_.state().here - from_) / (to_ - from_);
        const int sign = fill.side == Side::Buy ? 1 : -1;
        if (fill.refused) {
            // A refusal has no booked units. Check the attempted buy against
            // the price limit and retain its requested size from the look.
            if (!fill.margin || fill.steps || !fill.terms.highest || fill.price <= *fill.terms.highest)
                unexpected_refusal = true;
            actual.push_back({Refused, bar_, destination_, 0, double(sign * requested_), 0, t});
        } else {
            double closed = 0;
            for (const auto& cut : fill.taken) closed += cut.steps;
            actual.push_back({fill.margin ? Call : Order, bar_, phase_, fill.price, closed,
                              double(sign * fill.opened), t});
        }
    }
};

bool check(const char* name, Terms terms, Book::Script script, const std::vector<Bar>& bars,
           Reading want, std::initializer_list<Step> expected, double final_position) {
    Book book(terms, want.bar, script);
    for (const auto& bar : bars) book.play(bar);
    if (book.calculations != static_cast<int>(bars.size()) || std::isnan(book.position)) {
        std::fprintf(stderr, "%s NOT COMPARED: calculations %d/%zu, watched bar %d, position %g/%g\n",
                     name, book.calculations, bars.size(), want.bar, book.position, want.position);
        return false;
    }
    if (book.unexpected_refusal) {
        std::fprintf(stderr, "%s FAIL: expected only margin refusals above the price limit\n", name);
        return false;
    }
    const auto& actual = book.actual;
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
    if (i == 0) s.entry({"seed", Side::Sell, 100});
    if (i == 1) s.entry({"turn", Side::Buy, 500, market, 1000});
}

const std::vector<Bar> turn_bars{flat(900), flat(900), {900, 1250, 890, 1100, 1, 0}};
constexpr Step seed{Order, 1, Phase::Open, 900, 0, -100};
constexpr Step reversal{Order, 2, Phase::High, 1000, 100, 500};
constexpr Step read_turn{Calculate, 2, Phase::Close};
// Derived from version 5 rule 1; the earlier phase was not measured.
constexpr Step call_at_high(double units) { return {Call, 2, Phase::High, 1250, units, 0, 0}; }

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
    if (i == 0) s.entry({"long", Side::Buy, 20, market, 100});
}

void add_three(Book& s, int i) {
    enter(s, i);
    if (i == 1) s.order({"add", Side::Buy, 3});
}

void add_one(Book& s, int i) {
    enter(s, i);
    if (i == 1) s.order({"add", Side::Buy, 1});
}

void close_position(Book& s, int i) {
    enter(s, i);
    if (i == 1) s.close_all();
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
            s.cancel_all();
            s.order({"trim", Side::Sell, 3});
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
    if (i == 0) s.entry({"short", Side::Sell});
}

bool retry_after_buy(const char* name) {
    // Derived, not measured. To affect the retry, buy before the next
    // account look. A fee of 75 per unit keeps that look short.
    // 2831 / (107 + 75) gives 15; after the opening fee, 1706 remains.
    // At 113, equity 1616 cannot carry 14 * 116. The immediate cover
    // leaves 1616 - 2 * (3 + 75) = 1460, short of 13 * 113 by 9.
    // The new call fits: 12 * 116 = 1392. After its fee and slippage,
    // 1382 covers 12 * 113. Both buys trade on this bar at 116.
    return check(name, {2831, true, 0, 100, 3, 75}, [](Book& s, int i) {
        sell(s, i);
        if (i == 1) s.close({"short", 0, 2, market, true});
    }, short_bars, {1, -15, 1616},
       // The immediate buy precedes the second round. Its place is
       // derived from the rule; the old value had no TradingView reading.
       {short_fill, high_refusal, read_close, close_refusal,
        {Order, 1, Phase::Close, 116, 2}, closing_batch, {Call, 1, Phase::Close, 116, 1}}, -12);
}

bool buy_in_same_round(const char* name) {
    // Derived, not measured. A plain buy trades before the retry but
    // both were collected together. The price test still uses 14 * 116
    // = 1624 > 1616. After the buy, 1610 covers 13 * 113.
    return check(name, slipped, [](Book& s, int i) {
        sell(s, i);
        if (i == 1) s.order({"cover", Side::Buy, 2});
    }, short_bars, {1, -15, 1616},
       {short_fill, high_refusal, read_close, close_refusal, closing_batch,
        {Order, 1, Phase::Close, 116, 2}, close_refusal}, -13);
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
        if (i == 0) s.entry({"return", Side::Buy, 20, 100, 102});
        if (i == 1) s.close_all();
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
        {"buy_in_same_round", buy_in_same_round},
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
