#include <pineforge/bar.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Phase = NativePathPhase;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

// A reply names the point reached. A crossing names the stretch.
// The closing calculation has no path phase.
struct Event {
    char kind;     // E opened, X closed, M maintenance, C calculation, F follow-up
    Phase phase;
    double price;
    double units;  // signed opening or position, positive reduction
};

struct Observed : Event {
    std::string call_id{};
    std::uint64_t place = 0;
};

enum class Begin {
    Long, Short, Market, Stops, HeldShort, StopShort, LimitExit, StopExit, Gap, Leveraged,
    Entries, Exits, Five, Together, InTurn, LateCall, LateCallOnClose,
    BuyWithCall, BuyBeforeCall, CancelCall, RestingWithCall
};

struct Levels {
    bool buy = true;
    double first = absent, second = absent;
    double first_limit = absent, second_limit = absent;
};

class Book : public source::PineStrategyHost {
public:
    Book(Begin start, double capital, Levels levels) : start_(start), levels_(levels) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.calc_on_order_fills = start != Begin::RestingWithCall;
        config.process_orders_on_close = start == Begin::Long || start == Begin::Short
            || start == Begin::HeldShort || start == Begin::Gap || start == Begin::Leveraged
            || start == Begin::LateCallOnClose;
        config.pyramiding = 2;
        config.initial_capital = capital;
        if (start == Begin::BuyBeforeCall) config.margin_long = 50;
        if (start == Begin::Long || start == Begin::Short) {
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = 10;
        }
        if (start == Begin::LimitExit || start == Begin::StopExit) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = start == Begin::LimitExit ? 50 : 90;
        }
        if (start == Begin::Gap || start == Begin::Leveraged) {
            config.margin_long = config.margin_short = start == Begin::Gap ? 0 : 50;
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
            config.commission_value = start == Begin::Gap ? 0 : 1;
        }
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    std::vector<Observed> events;
    std::map<std::uint64_t, std::string> issued;
    std::string expected_call = "Margin call 0";
    double chart_close = absent;
    int resting = -1;

    void margin_call_issued(std::uint64_t number) override {
        link_.standing_orders([&](const source::OrderLink::StandingOrder& row) {
            if (row.family != source::PineOrderFamily::Margin) return true;
            if (!issued.emplace(row.place, "Margin call " + std::to_string(number)).second)
                throw std::logic_error("wrong pending label or repeated margin place");
            return false;
        });
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        const bool call = fill.definition->origin == native_order::RequestOrigin::KernelLiquidation;
        const bool open = fill.opened_units != 0;
        const bool follow = fill.request().label == "M";
        events.push_back({{follow ? 'F' : call ? 'M' : open ? 'E' : 'X', fill.cursor.point.path_phase,
                           fill.resolved_price, open ? fill.opened_units : fill.closed_units},
                          call ? fill.request().label : "", fill.request().call_ordinal});
    }

    void on_source_bar(const Bar& bar) override {
        const auto point = current_execution_point();
        const double held = signed_position_size();
        events.push_back({{'C', point ? point->decision.coordinate.path_phase : Phase::None,
                           point ? point->price : absent, held}});
        if (start_ == Begin::BuyWithCall || start_ == Begin::BuyBeforeCall
            || start_ == Begin::CancelCall || start_ == Begin::RestingWithCall) {
            call_at_high(events.back().phase);
            return;
        }
        if (start_ == Begin::Entries || start_ == Begin::Exits) {
            paired_orders(held);
            return;
        }
        if (start_ == Begin::Five || start_ == Begin::Together || start_ == Begin::InTurn) {
            immediate_closes(std::abs(held));
            return;
        }
        if (start_ == Begin::LateCall || start_ == Begin::LateCallOnClose) {
            if (pine_bar_index() == 0) {
                strategy_entry("short", false, absent, 98, 10);
            } else if (!reentered_ && events.back().phase == Phase::None) {
                reentered_ = true;
                strategy_close("short");
            }
            return;
        }
        const bool chain = start_ == Begin::Gap || start_ == Begin::Leveraged;
        const bool priced_exit = start_ == Begin::LimitExit || start_ == Begin::StopExit;
        if (pine_bar_index() == 0) {
            if (start_ == Begin::Stops) {
                strategy_entry("first", true, absent, 101, 1);
                strategy_entry("second", true, absent, 102, 1);
            } else if (start_ == Begin::StopShort) {
                strategy_entry("short", false, absent, 98, 10);
            } else if (chain) {
                strategy_entry("seed", false, absent, start_ == Begin::Gap ? 105 : absent, 20);
            } else {
                strategy_entry("seed", priced_exit || start_ == Begin::Long || start_ == Begin::Market,
                               absent, absent, start_ == Begin::Market ? 1 : 10);
            }
            return;
        }
        if (start_ == Begin::Stops || start_ == Begin::StopShort || start_ == Begin::HeldShort)
            return;
        if (priced_exit) {
            if (held > 0)
                strategy_exit("exit", "seed", start_ == Begin::LimitExit ? 102 : absent,
                              start_ == Begin::StopExit ? 98 : absent);
            else if (!reentered_ && closed_trade_count()) {
                reentered_ = true;
                chart_close = bar.close;
                strategy_entry("next", false);
            }
            return;
        }
        if (held != 0) strategy_close(reentered_ ? "next" : "seed");
        else if (!reentered_) {
            reentered_ = true;
            strategy_entry("next", chain, absent, absent, chain ? 18 : 1);
        }
    }

private:
    void call_at_high(Phase phase) {
        if (pine_bar_index() == 0) {
            if (start_ == Begin::BuyBeforeCall) {
                strategy_order("near", true, 10, absent, 101);
                strategy_order("far", true, 10, absent, 102);
            } else {
                strategy_order("near", false, 10, 101);
                strategy_order("far", false, 10, 102);
                if (start_ == Begin::RestingWithCall) {
                    strategy_order("bid", true, 1, 98);
                    resting = pending_order_count();
                }
            }
        } else if (start_ == Begin::RestingWithCall && pine_bar_index() == 1) {
            // With fill calculations off the first chance to send M
            // after the sales is the closing calculation.
            strategy_order("M", true, 1);
        } else if (phase == Phase::High) {
            if (start_ == Begin::CancelCall) {
                if (issued.size() != 1 || issued.begin()->second != expected_call
                    || pending_order_count() != 1)
                    throw std::logic_error("expected the first margin order at the high");
                strategy_cancel_all();
                if (pending_order_count()) throw std::logic_error("margin order survived cancellation");
                expected_call = "Margin call 1";
            } else strategy_order("M", true, 1);
        }
    }

    void paired_orders(double held) {
        const bool exits = start_ == Begin::Exits;
        if (pine_bar_index() == 0) {
            if (exits) {
                strategy_entry("seed", levels_.buy, absent, absent, 2);
            } else {
                strategy_entry("near", levels_.buy, levels_.first_limit, levels_.first, 1);
                if (std::isfinite(levels_.second))
                    strategy_entry("far", levels_.buy, levels_.second_limit, levels_.second, 1);
            }
            return;
        }
        if (exits && !armed_) {
            armed_ = true;
            strategy_exit("near", "seed", absent, levels_.first, absent, absent, absent, 100, {}, 1);
            strategy_exit("far", "seed", absent, levels_.second, absent, absent, absent, 100, {}, 1);
        }
        if (!reentered_ && (exits ? closed_trade_count() == 2 : std::abs(held) == 2)) {
            reentered_ = true;
            strategy_order("M", !levels_.buy, 1);
        }
    }

    // Every close is sent with immediately = true.
    void immediate_closes(double held) {
        const bool five = start_ == Begin::Five;
        if (pine_bar_index() == 0) {
            // In turn: a stop whose level is already passed fills at the open.
            strategy_entry("first", levels_.buy, absent, levels_.first, five ? 5 : 1);
            if (start_ == Begin::Together) strategy_entry("second", levels_.buy, absent, absent, 1);
        } else if (five) {
            if (held > 0) strategy_close("first", "", 1, absent, true);
        } else if (held == 2) {
            strategy_close("first", "", absent, absent, true, 1);
            strategy_close("second", "", absent, absent, true, 2);
        } else if (held == 1 && !reentered_) {
            reentered_ = true;
            strategy_entry("second", levels_.buy, absent, absent, 1);
        }
    }

    Begin start_;
    Levels levels_;
    bool armed_ = false;
    bool reentered_ = false;
};

// The pending copy has text and a hash, but no queue place. Join the
// two views by index before the next order can change the queue.
struct PendingBook final : Book {
    using Book::Book;
    struct Snapshot {
        std::uint64_t place, hash;
        std::string id;
        char moment;
        double price;
    };
    std::vector<Snapshot> snapshots;

    void snapshot(char moment, double price) {
        int index = 0;
        link_.standing_orders([&](const source::OrderLink::StandingOrder& row) {
            const int slot = index++;
            if (row.family != source::PineOrderFamily::Margin) return true;
            pf_pending_order_v1_t copy{};
            if (observe_pending_copy_v1(slot, &copy) != 0 || copy.id_truncated
                || row.id != copy.id)
                throw std::logic_error("pending copy disagrees with the standing order");
            snapshots.push_back({row.place, copy.id_hash64, copy.id, moment, price});
            return true;
        });
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext& context) override {
        snapshot('F', fill.resolved_price);
        Book::on_native_applied_event(fill, context);
    }

    void on_source_bar(const Bar& bar) override {
        const auto point = current_execution_point();
        if (point) snapshot('C', point->price);
        Book::on_source_bar(bar);
    }
};

bool counts_the_calculation_and_not_both_fills() {
    // The two stops fill separately on the rise. The run counts the single
    // script calculation at the high.
    const Bar bars[] = {{100, 100, 100, 100, 1, 60'000}, {100, 104, 92, 99, 1, 120'000}};
    Book book(Begin::Stops, 1000, {});
    book.run(bars, 2, "1", "1");
    std::string sequence;
    for (const auto& event : book.events) sequence += event.kind;
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != 2
        || sequence != "CEECC" || book.events[3].phase != Phase::High
        || book.events[4].phase != Phase::None) {
        std::fprintf(stderr, "fill budget NOT COMPARED: status %d/0, error '%s'/'', bars %lld/2, "
                     "events %s/CEECC, reply and close phases %d/%d and %d/%d\n",
                     book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), sequence.c_str(),
                     book.events.size() > 3 ? static_cast<int>(book.events[3].phase) : -1,
                     static_cast<int>(Phase::High),
                     book.events.size() > 4 ? static_cast<int>(book.events[4].phase) : -1,
                     static_cast<int>(Phase::None));
        return false;
    }
    const auto counted = book.native_recalculation_count();
    const auto skipped = book.native_recalculations_skipped();
    // expectation corrected: 2 -> 1, because the count says "how many recalculations the kernel
    // has driven" (native_host.hpp), and a script has one for all the fills of a stop.
    if (counted == 1 && skipped == 0) return true;
    std::fprintf(stderr, "FAIL fill budget: counted %llu/1, skipped %llu/0\n",
                 static_cast<unsigned long long>(counted), static_cast<unsigned long long>(skipped));
    return false;
}

// The mirror's id hash (pine_adapter.cpp copy_pending_prefixed_string):
// FNV-1a over the id's bytes, from the engine's start value as written there.
std::uint64_t mirror_id_hash(const std::string& id) {
    std::uint64_t value = 1469598103934665603ULL;
    for (const unsigned char byte : id) {
        value ^= byte;
        value *= 1099511628211ULL;
    }
    return value;
}

// The buy at 102 leaves a shortage, and its call waits without an id. The
// look at 110 makes the order, also when funds are no longer short there
// (rule 21). With 1000 nothing is missing, 1170 against 20 * 110 / 2 = 1100:
// the call keeps its place. With 925 funds are still short, 1095: that is a
// new call with a later place. The call it replaces had no order yet, so it
// used no number, and both runs show number 0.
bool pending_order_names(double capital, bool same_call) {
    const Bar bars[] = {{100, 100, 100, 100, 1, 60'000}, {100, 110, 99, 109, 1, 120'000}};
    PendingBook buys(Begin::BuyBeforeCall, capital, {});
    PendingBook capped(Begin::Market, 1000, {});
    capped.set_pine_risk_max_intraday_filled_orders(1);
    buys.run(bars, 2, "1", "1");
    capped.run(bars, 2, "1", "1");
    const auto& orders = buys.snapshots;
    const auto& closes = capped.snapshots;
    if (buys.last_run_status() || capped.last_run_status() || orders.size() < 2 || closes.empty()) {
        std::fprintf(stderr, "NOT COMPARED: pending snapshots %zu/at least 2, cap snapshots %zu/at least 1, "
                     "status %d/0 and %d/0\n", orders.size(), closes.size(),
                     buys.last_run_status(), capped.last_run_status());
        return false;
    }
    const auto& waiting = orders.front();
    const auto& made = orders[1];
    const auto& cap = closes.front();
    // A fill-cap close carries the limit's text. Each hash is that of the
    // row's own id.
    if (waiting.moment == 'F' && waiting.price == 102 && made.moment == 'C' && made.price == 110
        && waiting.place && (same_call ? made.place == waiting.place : made.place > waiting.place)
        && cap.moment == 'F' && cap.price == 100
        && waiting.id.empty() && made.id == "Margin call 0"
        && cap.id == "Close Position (Max number of filled orders in one day)"
        && waiting.hash == mirror_id_hash(waiting.id) && made.hash == mirror_id_hash(made.id)
        && cap.hash == mirror_id_hash(cap.id)) return true;
    std::fprintf(stderr, "FAIL pending ids with %g: waiting '%s' place %llu, made '%s' place %llu, cap '%s'\n",
                 capital, waiting.id.c_str(), static_cast<unsigned long long>(waiting.place),
                 made.id.c_str(), static_cast<unsigned long long>(made.place), cap.id.c_str());
    return false;
}

bool check(const char* name, Begin start, double capital, Bar path,
           const std::vector<Event>& expected, Levels levels = {}, const Bar* later = nullptr) {
    const double initial = start == Begin::Gap ? 110 : 100;
    const Bar bars[] = {{initial, initial, initial, initial, 1, 60'000}, path, later ? *later : Bar{}};
    const int count = later ? 3 : 2;
    Book book(start, capital, levels);
    book.run(bars, count, "1", "1");
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != count) {
        std::fprintf(stderr, "%s NOT COMPARED: expected status 0, no error and %d bars; "
                     "got %d, '%s' and %lld bars\n", name, count, book.last_run_status(),
                     book.last_error().c_str(), static_cast<long long>(book.script_bars_processed()));
        return false;
    }
    if (start == Begin::RestingWithCall && book.resting != 3) {
        std::fprintf(stderr, "%s NOT COMPARED: resting sales and bid %d/3\n", name, book.resting);
        return false;
    }
    if (book.events.size() != expected.size()) {
        std::fprintf(stderr, "%s FAIL: expected %zu events, got %zu; sequence NOT COMPARED\n",
                     name, expected.size(), book.events.size());
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = book.events[i];
        const auto& e = expected[i];
        const auto* id = e.kind == 'M' ? book.expected_call.c_str() : "";
        const auto issue = book.issued.find(a.place);
        if (a.kind == e.kind && a.phase == e.phase && a.price == e.price && a.units == e.units
            && a.call_id == id && (e.kind != 'M' ||
                (issue != book.issued.end() && issue->second == book.expected_call)))
            continue;
        std::fprintf(stderr, "%s FAIL event %zu: expected %c phase %d at %g units %g id '%s'; "
                     "got %c phase %d at %g units %g id '%s'\n", name, i, e.kind,
                     static_cast<int>(e.phase), e.price, e.units, id, a.kind,
                     static_cast<int>(a.phase), a.price, a.units, a.call_id.c_str());
        return false;
    }
    if ((start == Begin::LimitExit || start == Begin::StopExit) && book.chart_close != path.close) {
        std::fprintf(stderr, "%s FAIL: expected chart close %g at entry, got %g\n",
                     name, path.close, book.chart_close);
        return false;
    }
    return true;
}
} // namespace

int main() {
    constexpr auto O = Phase::Open, H = Phase::High, L = Phase::Low;
    constexpr auto C = Phase::Close, end = Phase::None;
    constexpr Event signal{'C', end, 100, 0};
    const Bar path{99, 103, 90, 101, 1, 120'000};
    // Ten at 100 leave 995 after the fee. The call must wait for 99,
    // even for the short which is funded again by then.
    // Derived from version 5 rule 1; the earlier phase was not measured.
    bool ok = check("R1 long then short", Begin::Long, 1005, path, {
        signal, {'E', C, 100, 10}, {'M', O, 99, 1}, {'C', O, 99, 9},
        {'X', O, 99, 9}, {'C', H, 103, 0}, {'E', H, 103, -1},
        {'C', L, 90, -1}, {'X', L, 90, 1}, {'C', end, 101, 0}});
    // Derived from version 5 rule 1; the earlier phase was not measured.
    ok &= check("R2 short then short", Begin::Short, 1005, path, {
        signal, {'E', C, 100, -10}, {'M', O, 99, 1}, {'C', O, 99, -9},
        {'X', O, 99, 9}, {'C', H, 103, 0}, {'E', H, 103, -1},
        {'C', L, 90, -1}, {'X', L, 90, 1}, {'C', end, 101, 0}});
    // Derived from version 5 rule 1; the earlier phase was not measured.
    ok &= check("R3 market chain", Begin::Market, 1000, path, {
        signal, {'E', O, 99, 1}, {'C', O, 99, 1}, {'X', O, 99, 1},
        {'C', H, 103, 0}, {'E', H, 103, -1}, {'C', L, 90, -1},
        {'X', L, 90, 1}, {'C', end, 101, 0}});
    ok &= check("R4 two stops", Begin::Stops, 1000, path, {
        signal, {'E', H, 101, 1}, {'E', H, 102, 1}, {'C', H, 103, 2},
        {'C', end, 101, 2}});
    // At 103 equity is 1000 against 1030; the buy fills at the high.
    // Derived from version 5 rule 1; the earlier phase was not measured.
    ok &= check("R5 call at high", Begin::HeldShort, 1030, path, {
        signal, {'E', C, 100, -10}, {'M', H, 103, 1}, {'C', L, 90, -9},
        {'C', end, 101, -9}});
    ok &= check("R6 call at close", Begin::StopShort, 1040,
                {100, 104, 90, 103, 1, 120'000}, {
        signal, {'E', L, 98, -10}, {'C', L, 90, -10}, {'C', end, 103, -10},
        {'M', C, 103, 1}});
    // Half of 4385 + 20 buys 20 at 110, versus 21 at the exit, 23 at
    // the chart close, or 19 before including the realized gain.
    ok &= check("R7 limit then default size", Begin::LimitExit, 4385,
                {100, 110, 80, 93, 1, 120'000}, {
        signal, {'E', O, 100, 10}, {'C', O, 100, 10}, {'X', H, 102, 10},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'C', H, 110, 0}, {'E', H, 110, -20}, {'C', L, 80, -20}, {'C', end, 93, -20}});
    // 90% of 1010 funds ten at the low. Using the final close for
    // admission refuses the short. The later rise calls the whole lot.
    ok &= check("R8 stop then market", Begin::StopExit, 1030,
                {100, 120, 90, 118, 1, 120'000}, {
        signal, {'E', O, 100, 10}, {'C', O, 100, 10}, {'X', L, 98, 10},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'C', L, 90, 0}, {'E', L, 90, -10}, {'C', H, 120, -10},
        {'M', H, 120, 10}, {'C', end, 118, 0}});
    // With fees, 960 remains after covering. Eighteen fit at the low
    // (810 margin) but not at the chart close (1080).
    const Bar rally{100, 130, 90, 120, 1, 120'000};
    ok &= check("R9 carried stop", Begin::Gap, 1000, rally, {
        {'C', end, 110, 0}, {'E', O, 100, -20}, {'C', O, 100, -20},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'X', O, 100, 20}, {'C', L, 90, 0}, {'E', L, 90, 18},
        {'C', H, 130, 18}, {'X', H, 130, 18}, {'C', end, 120, 0}});
    ok &= check("R9 waiting call", Begin::Leveraged, 1000, rally, {
        signal, {'E', C, 100, -20}, {'M', O, 100, 1}, {'C', O, 100, -19},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'X', O, 100, 19}, {'C', L, 90, 0}, {'E', L, 90, 18},
        {'C', H, 130, 18}, {'X', H, 130, 18}, {'C', end, 120, 0}});

    // recorded on TradingView with owned scripts (2026-12-12): two fills in one stretch get one calculation
    // M is an opposing one-unit market order. Its receipt is F in the
    // trace, distinct from the maintenance receipts in the rows above.
    const Bar up{100, 106, 90, 99, 1, 120'000};
    const Bar down{100, 110, 94, 101, 1, 120'000};
    ok &= check("R10 two sell stops", Begin::Entries, 1000, down, {
        signal, {'E', L, 98, -1}, {'E', L, 96, -1}, {'C', L, 94, -2},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'F', L, 94, 1}, {'C', H, 110, -1}, {'C', end, 101, -1}},
        {false, 98, 96});
    // A gap reaches only the nearer stop. The two decisions cannot merge.
    ok &= check("R10 separate stretches", Begin::Entries, 1000,
                {97, 110, 94, 101, 1, 120'000}, {
        signal, {'E', O, 97, -1}, {'C', O, 97, -1}, {'E', L, 96, -1},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'C', L, 94, -2}, {'F', L, 94, 1}, {'C', H, 110, -1}, {'C', end, 101, -1}},
        {false, 98, 96});
    // Both limits can execute as soon as their respective stops arm.
    ok &= check("R11 buy at activation", Begin::Entries, 1000, up, {
        signal, {'E', H, 102, 1}, {'E', H, 104, 1}, {'C', H, 106, 2},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'F', H, 106, 1}, {'C', L, 90, 1}, {'C', end, 99, 1}},
        {true, 102, 104, 103, 105});
    ok &= check("R11 sell at activation", Begin::Entries, 1000, down, {
        signal, {'E', L, 98, -1}, {'E', L, 96, -1}, {'C', L, 94, -2},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'F', L, 94, 1}, {'C', H, 110, -1}, {'C', end, 101, -1}},
        {false, 98, 96, 97, 95});
    // Activation alone triggers no decision. Both limits wait for the return.
    ok &= check("R12 buy on return", Begin::Entries, 1000, up, {
        signal, {'E', L, 98, 1}, {'E', L, 96, 1}, {'C', L, 90, 2},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'F', L, 90, 1}, {'C', end, 99, 1}}, {true, 102, 104, 98, 96});
    ok &= check("R12 sell on return", Begin::Entries, 1000, down, {
        signal, {'E', H, 102, -1}, {'E', H, 104, -1}, {'C', H, 110, -2},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'F', H, 110, 1}, {'C', end, 101, -1}}, {false, 98, 96, 102, 104});
    ok &= check("R13 two long exits", Begin::Exits, 1000, down, {
        signal, {'E', O, 100, 2}, {'C', O, 100, 2}, {'X', L, 98, 1},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'X', L, 96, 1}, {'C', L, 94, 0}, {'F', L, 94, -1},
        {'C', H, 110, -1}, {'C', end, 101, -1}}, {true, 98, 96});
    ok &= check("R13 two short exits", Begin::Exits, 1000, up, {
        signal, {'E', O, 100, -2}, {'C', O, 100, -2}, {'X', H, 102, 1},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'X', H, 104, 1}, {'C', H, 106, 0}, {'F', H, 106, 1},
        {'C', L, 90, 1}, {'C', end, 99, 1}}, {false, 102, 104});
    const Bar later{101, 102, 95, 99, 1, 180'000};
    ok &= check("R14 last leg", Begin::Entries, 1000,
                {100, 110, 94, 95, 1, 120'000}, {
        signal, {'E', C, 98, 1}, {'E', C, 96, 1}, {'C', end, 95, 2},
        {'F', O, 101, 1}, {'C', O, 101, 1}, {'C', end, 99, 1}},
        {true, 102, 104, 98, 96}, &later);
    // The first dip precedes activation. Prove the order survives by
    // reaching its limit again on the following bar.
    ok &= check("R15 limit before stop", Begin::Entries, 1000, down, {
        signal, {'C', end, 101, 0}, {'E', L, 98, 1}, {'C', L, 95, 1},
        {'C', end, 99, 1}}, {true, 104, absent, 98}, &later);

    // Recorded on TradingView with owned scripts (2026-12-13), long and
    // short. An immediate close trades where the calculation that sent it
    // stands, and the next calculation is the first to see it.
    // Five units, one closed per calculation: four go on the entry bar at
    // its four points, the last one at the close of the next bar.
    ok &= check("R16 five long units", Begin::Five, 1000, path, {
        // Derived from version 5 rule 1; the earlier phase was not measured.
        signal, {'E', O, 99, 5}, {'C', O, 99, 5}, {'X', O, 99, 1}, {'C', H, 103, 4},
        {'X', H, 103, 1}, {'C', L, 90, 3}, {'X', L, 90, 1}, {'C', end, 101, 2},
        {'X', end, 101, 1}, {'C', end, 99, 1}, {'X', end, 99, 1}}, {}, &later);
    ok &= check("R16 five short units", Begin::Five, 1000, path, {
        // Derived from version 5 rule 1; the earlier phase was not measured.
        signal, {'E', O, 99, -5}, {'C', O, 99, -5}, {'X', O, 99, 1}, {'C', H, 103, -4},
        {'X', H, 103, 1}, {'C', L, 90, -3}, {'X', L, 90, 1}, {'C', end, 101, -2},
        {'X', end, 101, 1}, {'C', end, 99, -1}, {'X', end, 99, 1}}, {false}, &later);
    // Two entries sent together: the calculation at the open sees both, so
    // both closes fill at the open's price.
    ok &= check("R17 two entries sent together", Begin::Together, 1000, path, {
        // Derived from version 5 rule 1; the earlier phase was not measured.
        signal, {'E', O, 99, 1}, {'E', O, 99, 1}, {'C', O, 99, 2}, {'X', O, 99, 1},
        {'X', O, 99, 1}, {'C', H, 103, 0}, {'C', end, 101, 0}});
    // The second is sent after the first one's fill. It trades at the open
    // too, but is first seen at the first extreme, where both closes fill.
    ok &= check("R18 second entry sent after the first", Begin::InTurn, 1000, path, {
        // Derived from version 5 rule 1; the earlier phase was not measured.
        signal, {'E', O, 99, 1}, {'C', O, 99, 1}, {'E', O, 99, 1}, {'C', H, 103, 2},
        {'X', H, 103, 1}, {'X', H, 103, 1}, {'C', L, 90, 0}, {'C', end, 101, 0}}, {true, 90});

    // Derived, not measured: these prices are invented. The check at the
    // close finds the shortage, the closing calculation still sees all ten
    // units, and the call trades at the close itself. The script's own close
    // comes after it and keeps the ten units of its call, so it closes nine
    // and opens one. TradingView showed that size for a close at the next
    // open (measured 2026-12-12), and that order and size at the same close
    // (measured 2026-12-13, long and short, with and without fill
    // calculations).
    const Bar rise{100, 104, 90, 103, 1, 120'000};
    ok &= check("R19 call at close, then the script's order on close", Begin::LateCallOnClose, 1040, rise, {
        signal, {'E', L, 98, -10}, {'C', L, 90, -10}, {'C', end, 103, -10},
        {'M', C, 103, 1}, {'E', C, 103, 1}});
    ok &= check("R19 call at close, then the next open", Begin::LateCall, 1040, rise, {
        signal, {'E', L, 98, -10}, {'C', L, 90, -10}, {'C', end, 103, -10},
        {'M', C, 103, 1}, {'E', O, 101, 1}, {'C', O, 101, 1}, {'C', end, 99, 1}}, {}, &later);

    // Derived from rules 19b and 21, not measured: 2060 - 1770 calls
    // eight. A buy of one alone would leave 19 * 103 > 1770.
    // expectation corrected: -11 -> -12, because that buy is refused.
    const Bar peak{100, 103, 96, 97, 1, 120'000};
    ok &= check("R20 older buy at the high", Begin::BuyWithCall, 1800, peak, {
        signal, {'E', H, 101, -10}, {'E', H, 102, -10}, {'C', H, 103, -20},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'M', H, 103, 8}, {'C', L, 96, -12}, {'C', end, 97, -12}});

    // Recorded on TradingView (2026-12-13): a waiting call stays when a later
    // look finds nothing short, and in one round buys trade before sells, the
    // older first within a side. Derived from that, not measured: the second
    // stop leaves 1010 against 1020, calling one; the high funds 21 units but
    // keeps the sell, so the buy trades ahead of it at the start of the last
    // stretch.
    ok &= check("R21 buy before the older sell", Begin::BuyBeforeCall, 1000,
                {100, 110, 99, 109, 1, 120'000}, {
        signal, {'E', H, 101, 10}, {'E', H, 102, 10}, {'C', H, 110, 20},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'F', H, 110, 1}, {'M', H, 110, 1}, {'C', end, 109, 20}});

    // Recorded on TradingView (2026-12-13): strategy.cancel_all takes a
    // waiting margin call away, and the next look that finds the account
    // short sends a new call of its own size, which trades at that point's
    // price. Derived from that, not measured: the low finds 1910 against
    // 1920 and sends a buy for one.
    ok &= check("R22 cancel at the high", Begin::CancelCall, 1800, peak, {
        signal, {'E', H, 101, -10}, {'E', H, 102, -10}, {'C', H, 103, -20},
        // Derived from version 5 rule 1; the earlier phase was not measured.
        {'M', L, 96, 1}, {'C', end, 97, -19}});

    // Derived, not measured: without fill calculations only the call trades
    // from the high; the bid still fills on the fall and the closing
    // calculation's market order waits for the next open.
    ok &= check("R23 call without fill calculations", Begin::RestingWithCall, 1800, peak, {
        // Derived from version 5 rule 1; the earlier phase was not measured.
        signal, {'E', H, 101, -10}, {'E', H, 102, -10}, {'M', H, 103, 8},
        {'X', L, 98, 1}, {'C', end, 97, -11}, {'F', O, 101, 1}, {'C', end, 99, -10}}, {}, &later);
    ok &= check("R23 funded path", Begin::RestingWithCall, 2600, peak, {
        signal, {'E', H, 101, -10}, {'E', H, 102, -10},
        {'X', L, 98, 1}, {'C', end, 97, -19}, {'F', O, 101, 1}, {'C', end, 99, -18}}, {}, &later);
    ok &= counts_the_calculation_and_not_both_fills();
    ok &= pending_order_names(1000, true);
    ok &= pending_order_names(925, false);
    return ok ? 0 : 1;
}
