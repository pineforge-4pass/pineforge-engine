#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/execution.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kCapital = 10000.0;
constexpr double kPercent = 0.5;
constexpr std::int64_t kHour = 3600000;
constexpr char kDrawdownText[] = "Close Position (Max Drawdown)";
int failures = 0;

struct Tape {
    std::vector<Bar> bars;
    Tape(int count, double price) {
        for (int i = 0; i < count; ++i)
            bars.push_back({price, price, price, price, 1.0, i * kHour});
    }
    Tape& at(int index, double price) {
        bars[static_cast<std::size_t>(index)] =
            {price, price, price, price, 1.0, index * kHour};
        return *this;
    }
    Tape& from(int index, double price) {
        for (int i = index; i < static_cast<int>(bars.size()); ++i) at(i, price);
        return *this;
    }
    double fill_price(int order_bar) const {
        return bars[static_cast<std::size_t>(order_bar + 1)].open;
    }
};

std::string row_text(const Trade& row, int cause) {
    char buf[512];
    std::snprintf(buf, sizeof buf,
        "%s %.17g @%lld:%.17g->%lld:%.17g pnl=%.17g entry='%s' id='%s' c='%s' cause=%d",
        row.is_long ? "L" : "S", row.qty,
        static_cast<long long>(row.entry_time / kHour), row.entry_price,
        static_cast<long long>(row.exit_time / kHour), row.exit_price, row.pnl,
        row.entry_id.c_str(), row.exit_id.c_str(), row.exit_comment.c_str(), cause);
    return buf;
}

std::string outcome_text(const BacktestEngine& host, double position) {
    std::string out;
    for (int i = 0; i < host.report_trade_count(); ++i) {
        out += row_text(host.get_report_trade(i), host.closed_trade_close_cause(i));
        out += " | ";
    }
    char buf[64];
    std::snprintf(buf, sizeof buf, "pos=%.17g", position);
    return out + buf;
}

struct ExpectedRow {
    Trade trade;
    execution::CloseCause cause;
};

// Quantities and order bars come from the scenario. Market fills use the
// following open; the rule's close uses the triggering fill's bar and price.
ExpectedRow expected_row(const Tape& tape, const char* entry, bool is_long,
                         double qty, int entry_order, int exit_order,
                         const char* exit_id, const char* comment,
                         execution::CloseCause cause = execution::CloseCause::Script) {
    Trade row{};
    row.entry_id = entry;
    row.is_long = is_long;
    row.qty = qty;
    row.entry_time = (entry_order + 1) * kHour;
    row.exit_time = (exit_order + 1) * kHour;
    row.entry_price = tape.fill_price(entry_order);
    row.exit_price = tape.fill_price(exit_order);
    row.pnl = qty * (is_long ? row.exit_price - row.entry_price
                            : row.entry_price - row.exit_price);
    row.exit_id = exit_id;
    row.exit_comment = comment;
    return {std::move(row), cause};
}

class Probe : public source::PineStrategyHost {
public:
    Probe() {
        initial_capital_ = kCapital;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        pyramiding_ = 3;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        slippage_ = 0;
        syminfo_mintick_ = 1.0;
    }
    double position() const { return physical_position().signed_units; }
    std::string outcome() const { return outcome_text(*this, position()); }
    std::vector<double> positions;
protected:
    int step() {
        positions.push_back(position());
        set_pine_risk_max_drawdown(kPercent, true);
        return pine_bar_index();
    }
    void buy(const char* id, double qty) {
        strategy_entry(id, true, kNaN, kNaN, qty);
    }
};

struct PairInputs {
    double a, b, opening, closing;
    int entry_order = 0;
    int close_order = 2;
    int later_order = 5;
};

class CloseA final : public Probe {
public:
    explicit CloseA(PairInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.entry_order) {
            buy("A", input_.a);
            buy("B", input_.b);
        }
        if (i == input_.close_order) {
            strategy_close("A");
            strategy_entry("P", true, input_.opening - 20.0, kNaN, 1.0);
        }
        if (i == input_.later_order) buy("C", 1.0);
    }
private:
    PairInputs input_;
};

class CloseB final : public Probe {
public:
    explicit CloseB(PairInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.entry_order) {
            buy("A", input_.a);
            buy("B", input_.b);
        }
        if (i == input_.close_order) strategy_close("B");
        if (i == input_.later_order) buy("C", 1.0);
    }
private:
    PairInputs input_;
};

struct ReversalInputs {
    double qty = 30.0, opening = 100.0, reversing = 97.0;
    int entry_order = 0, reverse_order = 4, later_order = 7;
};

class Reverse final : public Probe {
public:
    explicit Reverse(ReversalInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.entry_order) buy("A", input_.qty);
        if (i == input_.reverse_order)
            strategy_entry("R", false, kNaN, kNaN, input_.qty);
        if (i == input_.later_order) buy("C", 1.0);
    }
private:
    ReversalInputs input_;
};

struct AddInputs {
    double a = 25.0, add = 5.0, opening = 100.0, adding = 97.0;
    double recovery = 100.0, later_qty = 1.0;
    int entry_order = 0, add_order = 3, close_order = 5;
    int later_order = 25, later_close_order = 27;
};

class Add final : public Probe {
public:
    explicit Add(AddInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.entry_order) buy("A", input_.a);
        if (i == input_.add_order) buy("A2", input_.add);
        if (i == input_.close_order) strategy_close_all();
        if (i == input_.later_order) buy("D", input_.later_qty);
        if (i == input_.later_close_order) strategy_close("D");
    }
private:
    AddInputs input_;
};

struct PeakInputs {
    double a = 30.0, b = 5.0, later_qty = 10.0;
    double opening = 100.0, high_close = 110.0, closing = 101.0;
    int entry_order = 0, close_order = 3, later_order = 6, all_close_order = 8;
};

class Peak final : public Probe {
public:
    explicit Peak(PeakInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.entry_order) {
            buy("A", input_.a);
            buy("B", input_.b);
        }
        if (i == input_.close_order) strategy_close("A");
        if (i == input_.later_order) buy("C", input_.later_qty);
        if (i == input_.all_close_order) strategy_close_all();
    }
private:
    PeakInputs input_;
};

struct HoldInputs {
    double qty = 30.0, later_qty = 1.0;
    double opening = 100.0, underwater = 97.0, closing = 99.0;
    int entry_order = 0, close_order = 5, later_order = 8, later_close_order = 10;
};

class Hold final : public Probe {
public:
    explicit Hold(HoldInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.entry_order) buy("A", input_.qty);
        if (i == input_.close_order) strategy_close("A");
        if (i == input_.later_order) buy("D", input_.later_qty);
        if (i == input_.later_close_order) strategy_close("D");
    }
private:
    HoldInputs input_;
};

struct TwoStepInputs {
    double a, b;
    // Prices stay on the probe's price grid (mintick 1).
    double base = 100.0, up = 105.0, down = 101.0;
    int a_order = 0, b_order = 2, close_order = 4, all_close_order = 8;
    int later_order = 25, later_close_order = 27;
    double later_qty = 1.0;
};

class TwoStep final : public Probe {
public:
    explicit TwoStep(TwoStepInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.a_order) buy("A", input_.a);
        if (i == input_.b_order) buy("B", input_.b);
        if (i == input_.close_order) strategy_close("A");
        if (i == input_.all_close_order) strategy_close_all();
        if (i == input_.later_order) buy("D", input_.later_qty);
        if (i == input_.later_close_order) strategy_close("D");
    }
private:
    TwoStepInputs input_;
};

struct RaisedPeakInputs {
    double a = 20.0, e = 12.0, b = 4.0;
    // Prices stay on the probe's price grid (mintick 1).
    double base = 100.0, up = 105.0, down = 101.0;
    int a_order = 0, close_order = 2, e_close_order = 4;
    int later_order = 25, later_close_order = 27;
    double later_qty = 1.0;
};

class RaisedPeak final : public Probe {
public:
    explicit RaisedPeak(RaisedPeakInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.a_order) buy("A", input_.a);
        if (i == input_.close_order) {
            strategy_close("A");
            buy("E", input_.e);
            buy("B", input_.b);
        }
        if (i == input_.e_close_order) strategy_close("E");
        if (i == input_.later_order) buy("D", input_.later_qty);
        if (i == input_.later_close_order) strategy_close("D");
    }
private:
    RaisedPeakInputs input_;
};

struct MarkedPeakInputs {
    double a = 20.0, b = 16.0, e = 2.0;
    // Prices stay on the probe's price grid (mintick 1).
    double base = 100.0, up = 105.0, down = 101.0;
    int a_order = 0, close_order = 2, b_close_order = 4;
    int later_order = 25, later_close_order = 27;
    double later_qty = 1.0;
};

class MarkedPeak final : public Probe {
public:
    explicit MarkedPeak(MarkedPeakInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.a_order) {
            buy("A", input_.a);
            buy("B", input_.b);
        }
        if (i == input_.close_order) {
            strategy_close("A");
            buy("E", input_.e);
        }
        if (i == input_.b_close_order) strategy_close("B");
        if (i == input_.later_order) buy("D", input_.later_qty);
        if (i == input_.later_close_order) strategy_close("D");
    }
private:
    MarkedPeakInputs input_;
};

struct SameSessionInputs {
    double a = 23.0, add = 5.0, c = 10.0;
    double base = 100.0, low = 97.0, recovery = 100.0;
    int a_order = 0, add_order = 2, c_order = 4, close_order = 6;
    int later_order = 25, later_close_order = 27;
    double later_qty = 1.0;
};

class SameSession final : public Probe {
public:
    explicit SameSession(SameSessionInputs input) : input_(input) {
        process_orders_on_close_ = false;
    }
    void on_source_bar(const Bar&) override {
        const int i = step();
        if (i == input_.a_order) buy("A", input_.a);
        if (i == input_.add_order) buy("A2", input_.add);
        if (i == input_.c_order) buy("C", input_.c);
        if (i == input_.close_order) strategy_close_all();
        if (i == input_.later_order) buy("D", input_.later_qty);
        if (i == input_.later_close_order) strategy_close("D");
    }
private:
    SameSessionInputs input_;
};

bool near(double a, double b) { return std::abs(a - b) < 1e-9; }

template<class Host, class Input>
void run_adapter(const char* name, const Tape& tape, const Input& input,
                 const std::vector<ExpectedRow>& expected,
                 const std::vector<std::pair<int, double>>& positions = {}) {
    Host host(input);
    host.run(tape.bars.data(), static_cast<int>(tape.bars.size()), "60", "60", false);
    const int count = host.report_trade_count();
    const bool aligned = host.last_error().empty() && count == static_cast<int>(expected.size());
    bool ok = aligned;
    double expected_position = 0.0;
    std::string wanted;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& e = expected[i];
        if (e.trade.open_at_end)
            expected_position += e.trade.is_long ? e.trade.qty : -e.trade.qty;
        wanted += row_text(e.trade, static_cast<int>(e.cause)) + " | ";
        if (!aligned) continue;
        const auto a = host.get_report_trade(static_cast<int>(i));
        ok = ok && a.entry_id == e.trade.entry_id && a.is_long == e.trade.is_long
            && near(a.qty, e.trade.qty) && a.entry_time == e.trade.entry_time
            && a.exit_time == e.trade.exit_time && near(a.entry_price, e.trade.entry_price)
            && near(a.exit_price, e.trade.exit_price) && near(a.pnl, e.trade.pnl)
            && a.exit_id == e.trade.exit_id && a.exit_comment == e.trade.exit_comment
            && a.open_at_end == e.trade.open_at_end && near(a.commission, 0.0)
            && host.closed_trade_close_cause(static_cast<int>(i)) == static_cast<int>(e.cause);
    }
    ok = ok && near(host.position(), expected_position);
    for (const auto& checkpoint : positions) {
        const auto i = static_cast<std::size_t>(checkpoint.first);
        ok = ok && i < host.positions.size() && near(host.positions[i], checkpoint.second);
    }
    if (!ok) {
        ++failures;
        if (!aligned)
            std::printf("NOT COMPARED %s: expected %zu report rows and no error, got %d and '%s'\n",
                        name, expected.size(), count, host.last_error().c_str());
        std::printf("FAIL %s\n  observed %s\n  expected %spos=%.17g\n  error %s\n",
                    name, host.outcome().c_str(), wanted.c_str(), expected_position,
                    host.last_error().c_str());
        for (const auto& checkpoint : positions) {
            const auto i = static_cast<std::size_t>(checkpoint.first);
            if (i < host.positions.size())
                std::printf("  bar %d position %.17g expected %.17g\n",
                            checkpoint.first, host.positions[i], checkpoint.second);
            else
                std::printf("  NOT COMPARED: expected position %.17g on bar %d, got %zu bars\n",
                            checkpoint.second, checkpoint.first, host.positions.size());
        }
    }
}

void closing_loss_halts() {
    // Recorded on TradingView 2026-12-13: waiting orders stay working at the halt; what is held closes right behind the breaking fill at its price; later calls do not trade.
    // TradingView tape sha256:ee278ee1d5069aae226c93ae9287f1b1129a9e6ddb1d8e528f378e9b98260009
    const PairInputs s{30.0, 10.0, 100.0, 98.0};
    Tape tape(s.later_order + 4, s.opening);
    const int limit_bar = s.later_order + 2;
    tape.from(s.close_order, s.closing).at(limit_bar, s.opening - 20.0);
    const auto script = expected_row(tape, "A", true, s.a, s.entry_order,
                                    s.close_order, "Close entry(s) order A", "Close entry(s) order A"); // Entry close.
    const auto rule = expected_row(tape, "B", true, s.b, s.entry_order,
                                  s.close_order, kDrawdownText, kDrawdownText, // Drawdown close.
                                  execution::CloseCause::RiskLimit);
    // P stays working at the halt, fills later and remains open at the end.
    Trade waiting{};
    waiting.entry_id = "P";
    waiting.is_long = true;
    waiting.qty = 1.0;
    const auto& fill = tape.bars[static_cast<std::size_t>(limit_bar)];
    waiting.entry_time = fill.timestamp;
    waiting.entry_price = fill.open;
    waiting.open_at_end = true;
    waiting.exit_time = tape.bars.back().timestamp;
    waiting.exit_price = tape.bars.back().close;
    waiting.pnl = waiting.qty * (waiting.exit_price - waiting.entry_price);
    run_adapter<CloseA>("R1 closing loss halts", tape, s,
        {script, rule, {waiting, execution::CloseCause::RangeEnd}},
        {{s.close_order + 1, 0.0}, {s.later_order + 1, 0.0}, {limit_bar, 1.0}});
}

void marked_book_halts() {
    // TradingView tape sha256:5eb4683a5e0f5688d6a46520f577380b2c40c59d92b460617da6fe22f0154bb9
    const PairInputs s{25.0, 5.0, 100.0, 98.0};
    Tape tape(s.later_order + 3, s.opening);
    tape.from(s.close_order, s.closing);
    const double first_closed = std::min(s.a, s.b);
    run_adapter<CloseB>("R2 marked book halts", tape, s, {
        expected_row(tape, "A", true, first_closed, s.entry_order,
                     s.close_order, "Close entry(s) order B", "Close entry(s) order B"), // Entry close names the target even under FIFO.
        expected_row(tape, "A", true, s.a - first_closed, s.entry_order,
                     s.close_order, kDrawdownText, kDrawdownText, execution::CloseCause::RiskLimit), // Drawdown close.
        expected_row(tape, "B", true, s.b, s.entry_order,
                     s.close_order, kDrawdownText, kDrawdownText, execution::CloseCause::RiskLimit)}); // Drawdown close.
}

void reversal_halts() {
    // TradingView tape sha256:8a5bd165a195e74ecf72ce6336a369b7892828acef6ee5dccf662be38440dc4a
    const ReversalInputs s;
    Tape tape(s.later_order + 3, s.opening);
    tape.from(s.entry_order + 2, s.reversing);
    run_adapter<Reverse>("R3 reversal halts", tape, s, {
        expected_row(tape, "A", true, s.qty, s.entry_order, s.reverse_order, "R", "R"), // Turn uses its order id.
        expected_row(tape, "R", false, s.qty, s.reverse_order, s.reverse_order,
                     kDrawdownText, kDrawdownText, execution::CloseCause::RiskLimit)}); // Drawdown close.
}

void same_side_does_not_halt() {
    // TradingView tape sha256:0acb1158cea715b0e6cb5c6a838d997c6baf358c79df2433ad21a12fece399ac
    const AddInputs s;
    Tape tape(s.later_close_order + 3, s.opening);
    tape.from(s.entry_order + 2, s.adding).from(s.close_order + 1, s.recovery);
    run_adapter<Add>("R4 same side continues next day", tape, s, {
        expected_row(tape, "A", true, s.a, s.entry_order, s.close_order, "Close position order", "Close position order"), // Close all.
        expected_row(tape, "A2", true, s.add, s.add_order, s.close_order, "Close position order", "Close position order"), // Close all.
        expected_row(tape, "D", true, s.later_qty, s.later_order,
                     s.later_close_order, "Close entry(s) order D", "Close entry(s) order D")}, // Entry close.
        {{s.add_order + 1, s.a + s.add}});
}

void bar_close_peak_does_not_halt() {
    // R5, R6, R8 and R9, rules :87. expectation corrected: __close__<id> / "" ->
    // Close entry(s) order <id> twice; __close__ / "" -> Close position order
    // twice, because a trade with no supplied comment repeats its shown exit id.
    // TradingView tape sha256:566c1d58849f9f1660274618e85c5d7f41dcee96e849c6ae411c0b27cca0ab09
    const PeakInputs s;
    Tape tape(s.all_close_order + 3, s.opening);
    tape.from(s.entry_order + 2, s.high_close).from(s.close_order + 1, s.closing);
    run_adapter<Peak>("R5 fill equity peak", tape, s, {
        expected_row(tape, "A", true, s.a, s.entry_order, s.close_order,
                     "Close entry(s) order A", "Close entry(s) order A"),
        expected_row(tape, "B", true, s.b, s.entry_order, s.all_close_order,
                     "Close position order", "Close position order"),
        expected_row(tape, "C", true, s.later_qty, s.later_order,
                     s.all_close_order, "Close position order", "Close position order")},
        {{s.close_order + 1, s.b}, {s.later_order + 1, s.b + s.later_qty}});
}

void underwater_without_fills_does_not_halt() {
    // TradingView tape sha256:5beeac719db4c7b6d84c31bf94f8bd9ac80cecaac8483e9900ec0b9532f36fd5
    const HoldInputs s;
    Tape tape(s.later_close_order + 3, s.opening);
    tape.from(s.entry_order + 2, s.underwater).from(s.close_order, s.closing);
    run_adapter<Hold>("R6 underwater hold recovers", tape, s, {
        expected_row(tape, "A", true, s.qty, s.entry_order, s.close_order,
                     "Close entry(s) order A", "Close entry(s) order A"),
        expected_row(tape, "D", true, s.later_qty, s.later_order,
                     s.later_close_order, "Close entry(s) order D", "Close entry(s) order D")});
}

void profit_close_halts() {
    // TradingView tape sha256:a61368e0a2277f8939d4e338dca17545be75cbc6c86dac4b9c17bbcbf18a2f04
    const TwoStepInputs s{10.0, 20.0};
    Tape tape(s.later_close_order + 3, s.base);
    tape.from(s.b_order + 1, s.up).from(s.close_order + 1, s.down);
    // A realises s.a * (s.down - s.base) > 0; B is marked
    // s.b * (s.down - s.up). Equity is kCapital plus both amounts, so
    // kCapital - equity >= kPercent / 100 * kCapital at A's close fill.
    run_adapter<TwoStep>("R7 profit close halts", tape, s, {
        expected_row(tape, "A", true, s.a, s.a_order,
                     s.close_order, "Close entry(s) order A", "Close entry(s) order A"), // Entry close.
        expected_row(tape, "B", true, s.b, s.b_order,
                     s.close_order, kDrawdownText, kDrawdownText, execution::CloseCause::RiskLimit)}); // Drawdown close.
}

void peak_ignores_opening_fill() {
    // TradingView tape sha256:47ed90bb5e9edb0199e36bd3ef64165c93769ba36904dc7834b026991c29c701
    const TwoStepInputs s{12.0, 4.0};
    Tape tape(s.later_close_order + 3, s.base);
    tape.from(s.b_order + 1, s.up).from(s.close_order + 1, s.down);
    // At A's close fill, equity = kCapital + s.a * (s.down - s.base)
    // + s.b * (s.down - s.up). The drawdown kCapital - equity is far below
    // kPercent / 100 * kCapital. B's opening-fill equity is
    // kCapital + s.a * (s.up - s.base); its drawdown to the close-fill
    // equity exceeds kPercent / 100 times that opening-fill equity.
    // Raising the peak at B's opening fill would therefore halt this row.
    run_adapter<TwoStep>("R8 peak ignores opening fill", tape, s, {
        expected_row(tape, "A", true, s.a, s.a_order,
                     s.close_order, "Close entry(s) order A", "Close entry(s) order A"),
        expected_row(tape, "B", true, s.b, s.b_order,
                     s.all_close_order, "Close position order", "Close position order"),
        expected_row(tape, "D", true, s.later_qty, s.later_order,
                     s.later_close_order, "Close entry(s) order D", "Close entry(s) order D")});
}

void later_same_side_entry_fills() {
    // TradingView tape sha256:43dbd0bbe9a12b4c7252879895e295c6d20902b1f27129da13fbbac1c62180ae
    const SameSessionInputs s;
    Tape tape(s.later_close_order + 3, s.base);
    tape.from(s.add_order, s.low).from(s.close_order + 1, s.recovery);
    // At A2's fill A is marked s.a * (s.low - s.base), whose loss exceeds
    // kPercent / 100 * kCapital. No closing fill has tested that loss;
    // the same-side fill does not test it. A, A2 and C together cost
    // s.a * s.base + s.add * s.low + s.c * s.low, far below kCapital.
    run_adapter<SameSession>("R9 later same side entry fills", tape, s, {
        expected_row(tape, "A", true, s.a, s.a_order, s.close_order,
                     "Close position order", "Close position order"),
        expected_row(tape, "A2", true, s.add, s.add_order, s.close_order,
                     "Close position order", "Close position order"),
        expected_row(tape, "C", true, s.c, s.c_order, s.close_order,
                     "Close position order", "Close position order"),
        expected_row(tape, "D", true, s.later_qty, s.later_order,
                     s.later_close_order, "Close entry(s) order D", "Close entry(s) order D")},
        {{s.c_order + 1, s.a + s.add + s.c}});
}

void closing_fill_raises_peak() {
    // TradingView tape sha256:6c8004381906ce42c022be9b7214d6a583f0fd23e64bb73220be1888a5646ed9
    const RaisedPeakInputs s;
    Tape tape(s.later_close_order + 3, s.base);
    tape.from(s.close_order + 1, s.up).from(s.e_close_order + 1, s.down);
    // A realises s.a * (s.up - s.base) > 0, raising the peak to its
    // closing-fill equity, kCapital + s.a * (s.up - s.base).
    // E and B open at s.up and change nothing. At E's closing fill,
    // E realises s.e * (s.down - s.up) and B is marked s.b * (s.down - s.up).
    // The drawdown from the raised peak, (s.e + s.b) * (s.up - s.down),
    // is >= kPercent / 100 * (kCapital + s.a * (s.up - s.base)).
    // Equity there is kCapital + s.a * (s.up - s.base)
    // - (s.e + s.b) * (s.up - s.down) > kCapital, so a reference that
    // stays at kCapital would not halt. This row fails if a closing
    // fill does not raise the peak.
    run_adapter<RaisedPeak>("R10 closing fill raises peak", tape, s, {
        expected_row(tape, "A", true, s.a, s.a_order,
                     s.close_order, "Close entry(s) order A", "Close entry(s) order A"), // Entry close.
        expected_row(tape, "E", true, s.e, s.close_order,
                     s.e_close_order, "Close entry(s) order E", "Close entry(s) order E"), // Entry close.
        expected_row(tape, "B", true, s.b, s.close_order,
                     s.e_close_order, kDrawdownText, kDrawdownText, execution::CloseCause::RiskLimit)}); // Drawdown close.
}

void closing_fill_peak_counts_open_profit() {
    // TradingView tape sha256:8996c131d435ddb85b3dce0931a4fc720f6d81e341fbf07c34acfde6505f511e
    const MarkedPeakInputs s;
    Tape tape(s.later_close_order + 3, s.base);
    tape.from(s.close_order + 1, s.up).from(s.b_close_order + 1, s.down);
    // At A's closing fill, marked equity is kCapital + s.a * (s.up - s.base)
    // + s.b * (s.up - s.base): A realised, B still open and marked at s.up.
    // That is the raised peak; E opens at s.up and changes nothing.
    // At B's closing fill, B realises s.b * (s.down - s.base) and E is marked
    // s.e * (s.down - s.up). Equity is kCapital + s.a * (s.up - s.base)
    // + s.b * (s.down - s.base) + s.e * (s.down - s.up).
    // Drawdown is (s.b + s.e) * (s.up - s.down),
    // >= kPercent / 100 * (kCapital + (s.a + s.b) * (s.up - s.base)).
    // A realised-only reference, kCapital + s.a * (s.up - s.base), is below
    // that equity, so it would not halt; neither would a reference at kCapital.
    // This row fails if the peak leaves out the open profit of units still held.
    run_adapter<MarkedPeak>("R11 closing fill peak counts open profit", tape, s, {
        expected_row(tape, "A", true, s.a, s.a_order,
                     s.close_order, "Close entry(s) order A", "Close entry(s) order A"), // Entry close.
        expected_row(tape, "B", true, s.b, s.a_order,
                     s.b_close_order, "Close entry(s) order B", "Close entry(s) order B"), // Entry close.
        expected_row(tape, "E", true, s.e, s.close_order,
                     s.b_close_order, kDrawdownText, kDrawdownText, execution::CloseCause::RiskLimit)}); // Drawdown close.
}

void refused_entry_withdraws_only_its_waiting_order() {
    // A TradingView reading shows how rule 22 handles a refused entry; this tape is synthetic.
    struct RepeatAfterHalt final : Probe {
        RepeatAfterHalt() { process_orders_on_close_ = false; }
        void on_source_bar(const Bar&) override {
            const int i = step();
            if (i == 0) buy("A", 30.0);
            if (i == 1) {
                strategy_entry("X", true, 90.0, kNaN, 1.0);
                strategy_order("Y", true, 2.0, 95.0);
            }
            if (i == 2) strategy_close("A");
            if (i == 4) {
                strategy_entry("X", true, 92.0, kNaN, 1.0);
                strategy_order("Y", true, 2.0, 96.0);
            }
        }
    } host;

    Tape tape(6, 100.0);
    tape.from(3, 98.0); // A loses 60 at the open, past the drawdown limit of 50.
    tape.bars[5].low = 88.0; // Cross both old and both new limits without a gap.
    host.run(tape.bars.data(), static_cast<int>(tape.bars.size()), "60", "60", false);

    const auto closed = host.trade_count() ? host.get_trade(0) : Trade{};
    if (host.last_run_status() != 0 || !host.last_error().empty() || closed.entry_id != "A"
        || closed.exit_time != 3 * kHour || !near(closed.pnl, -60.0)) {
        ++failures;
        std::printf("NOT COMPARED R12 expected A to lose 60 on bar 3, observed %s, status %d error %s\n",
                    host.outcome().c_str(), host.last_run_status(), host.last_error().c_str());
        return;
    }
    const auto open = host.report_trade_count() > 1 ? host.get_report_trade(1) : Trade{};
    if (host.report_trade_count() != 2 || !open.open_at_end || open.entry_id != "Y"
        || !near(open.entry_price, 95.0) || !near(host.position(), 2.0)) {
        ++failures;
        std::printf("FAIL R12 expected only Y to fill after the halt, 2 at 95, observed %s\n",
                    host.outcome().c_str());
    }
}

struct DrawdownPair : Probe {
    const bool long_side;

    DrawdownPair(bool side, bool on_close) : long_side(side) {
        set_syminfo_string("tickerid", "AAA:XXX");
        process_orders_on_close_ = on_close;
    }

    void open_pair() {
        strategy_entry("A", long_side, kNaN, kNaN, 30.0);
        strategy_entry("B", long_side, kNaN, kNaN, 5.0);
    }
};

ExpectedRow fill_row(const char* id, bool side, double qty, int entry_bar, double entry_price,
                     int exit_bar, double exit_price, const char* script_exit = nullptr) {
    Trade row{};
    row.entry_id = id;
    row.is_long = side;
    row.qty = qty;
    row.entry_time = entry_bar * kHour;
    row.entry_price = entry_price;
    row.exit_time = exit_bar * kHour;
    row.exit_price = exit_price;
    row.pnl = qty * (side ? exit_price - entry_price : entry_price - exit_price);
    if (script_exit) {
        row.exit_id = row.exit_comment = script_exit; // Entry closes and turns use their exit id when no comment was sent.
        return {std::move(row), execution::CloseCause::Script};
    }
    row.exit_id = row.exit_comment = kDrawdownText; // Drawdown closes use the reason twice.
    return {std::move(row), execution::CloseCause::RiskLimit};
}

// Still held when the data ends, on bar 3 at 100.
ExpectedRow held_row(const char* id, bool side, double qty, int entry_bar, double entry_price) {
    auto row = fill_row(id, side, qty, entry_bar, entry_price, 3, 100);
    row.trade.exit_id = row.trade.exit_comment = "";
    row.trade.open_at_end = true;
    row.cause = execution::CloseCause::RangeEnd;
    return row;
}

void drawdown_after_opening_round() {
    // A TradingView reading shows rule 22 after the opening round; this tape is synthetic.
    struct AtOpen final : DrawdownPair {
        explicit AtOpen(bool side) : DrawdownPair(side, false) {}
        void on_source_bar(const Bar&) override {
            const int i = step();
            if (i == 0) open_pair();
            if (i == 1) {
                strategy_close("A");
                strategy_order("M", long_side, 2.0);
                strategy_order("L", long_side, 3.0, long_side ? 99.0 : 101.0);
            }
        }
    };
    for (bool side : {true, false}) {
        const double open = side ? 98.0 : 102.0;
        Tape tape(4, 100.0);
        tape.at(2, open);
        run_adapter<AtOpen>(side ? "R13 long open" : "R13 short open", tape, side, {
            fill_row("A", side, 30, 1, 100, 2, open, "Close entry(s) order A"), // Entry close.
            fill_row("B", side, 5, 1, 100, 2, open),
            fill_row("M", side, 2, 2, open, 2, open),
            fill_row("L", side, 3, 2, open, 2, open)}, {{2, 0.0}});
    }
}

void drawdown_after_order_on_close() {
    // A TradingView reading shows rule 22 after a fill at the close; this tape is synthetic.
    struct AtClose final : DrawdownPair {
        explicit AtClose(bool side) : DrawdownPair(side, true) {}
        void on_source_bar(const Bar&) override {
            const int i = step();
            if (i == 0) open_pair();
            if (i == 1) {
                strategy_close("A");
                strategy_order("L", long_side, 3.0, long_side ? 97.0 : 103.0);
            }
        }
    };
    for (bool side : {true, false}) {
        const double close = side ? 98.0 : 102.0;
        const double open = side ? 96.0 : 104.0;
        Tape tape(4, 100.0);
        tape.at(1, close).at(2, open);
        // docs/order-machine.md, risk limits: the close is made for everything
        // held at the look after the round, and it is never resized. In TradingView
        // recordings with an older market order the close keeps that size too.
        // Here it takes the 5, and the 3 that the limit opens stay to the end.
        run_adapter<AtClose>(side ? "R14 long close" : "R14 short close", tape, side, {
            fill_row("A", side, 30, 0, 100, 1, close, "Close entry(s) order A"), // Entry close.
            fill_row("B", side, 5, 0, 100, 2, open),
            held_row("L", side, 3, 2, open)}, {{2, side ? 3.0 : -3.0}});
    }
}

void drawdown_after_stop_on_the_way() {
    struct OnTheWay final : DrawdownPair {
        const double stop;
        explicit OnTheWay(double price) : DrawdownPair(price < 100.0, false), stop(price) {}
        void on_source_bar(const Bar&) override {
            const int i = step();
            if (i == 0) open_pair();
            if (i == 1) {
                strategy_order("S", !long_side, 30.0, kNaN, stop);
                strategy_order("L", long_side, 3.0, long_side ? 97.0 : 103.0);
            }
        }
    };
    for (bool side : {true, false}) {
        const double limit = side ? 97.0 : 103.0;
        const double extreme = side ? 96.0 : 104.0;
        Tape tape(4, 100.0);
        tape.bars[2].low = side ? extreme : 95.0;
        tape.bars[2].high = side ? 105.0 : extreme;
        for (double distance : {2.0, 1.0}) {
            const double stop = side ? 100.0 - distance : 100.0 + distance;
            const bool reached = distance == 2.0; // The 35 units lose 70 or 35 at the stop.
            const char* name = reached
                ? (side ? "R15 long stop" : "R15 short stop")
                : (side ? "R15 long extreme loss" : "R15 short extreme loss");
            // expectation corrected: with 35 lost at the stop and 53 at the extreme, B and L closed
            // at the extreme -> both are held to the end, because "The largest drawdown is counted
            // only at fills that end units." (recorded on TradingView). The limit is 50.
            run_adapter<OnTheWay>(name, tape, stop, {
                fill_row("A", side, 30, 1, 100, 2, stop, "S"),
                reached ? fill_row("B", side, 5, 1, 100, 2, extreme)
                        : held_row("B", side, 5, 1, 100),
                reached ? fill_row("L", side, 3, 2, limit, 2, extreme)
                        : held_row("L", side, 3, 2, limit)},
                {{2, reached ? 0.0 : side ? 8.0 : -8.0}});
        }
    }
}

} // namespace

int main() {
    closing_loss_halts();
    marked_book_halts();
    reversal_halts();
    same_side_does_not_halt();
    bar_close_peak_does_not_halt();
    underwater_without_fills_does_not_halt();
    profit_close_halts();
    peak_ignores_opening_fill();
    later_same_side_entry_fills();
    closing_fill_raises_peak();
    closing_fill_peak_counts_open_profit();
    refused_entry_withdraws_only_its_waiting_order();
    drawdown_after_opening_round();
    drawdown_after_order_on_close();
    drawdown_after_stop_on_the_way();
    std::printf("drawdown fill scenarios: failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
