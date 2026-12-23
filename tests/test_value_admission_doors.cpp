// Expectations are pinned from the admission brief, D1 and D2.
// This TU uses only the public header closure. It needs the eight-argument
// strategy_order, because the Order door passes its comment, and does not
// compile against the previous closure.
// No toolchain, private fixture, market data or admission-helper call is used.
#include <pineforge/bar.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();
// docs/order-machine.md, rule 25 (recorded on TradingView): the first two minutes precede the selected UTC date.
constexpr std::int64_t kT0 = 1704067200000LL - 2 * 60000LL;
constexpr std::int64_t kMinute = 60000LL;
int checks = 0;
int failures = 0;
int rows_run = 0;
std::string row_name;
std::string only_row;

#define CHECK(expr) do {                                                        \
    ++checks;                                                                  \
    if (!(expr)) {                                                             \
        ++failures;                                                            \
        std::printf("FAIL %s line %d: %s\n", row_name.c_str(), __LINE__, #expr); \
    }                                                                          \
} while (false)

enum class Door { Entry, Close, CloseToken, CloseAll, Exit, BracketCancel,
                  Cancel, CancelAll, Order };
enum class Arg { None, Id, Comment, OcaName, FromEntry, ExitId, Limit, Stop,
                 TrailPoints, TrailOffset, TrailPrice, Profit, Loss, Qty, Percent };
enum class Placement { Selected, Retained, Earlier, Ordinary, LegacyDropped };

struct Row {
    const char* label;
    Door door;
    Arg arg;
    const char* field;
    bool text;
    const char* empty_argument = "";
};

// The two exit numeric exclusions have pinned infinity behavior in
// test_fills_edge_l4d.cpp and are controls below.
const Row admitted[] = {
    // expectation corrected: an empty entry or order id is refused (RE10131, RE10129), as test_empty_id_refusal pins.
    {"entry.id", Door::Entry, Arg::Id, "entry.id", true, "RE10131"},
    {"entry.comment", Door::Entry, Arg::Comment, "entry.comment", true},
    {"entry.oca_name", Door::Entry, Arg::OcaName, "entry.oca_name", true},
    {"entry.limit_price", Door::Entry, Arg::Limit, "entry.limit_price", false},
    {"entry.stop_price", Door::Entry, Arg::Stop, "entry.stop_price", false},
    {"order.id", Door::Order, Arg::Id, "order.id", true, "RE10129"},
    {"order.comment", Door::Order, Arg::Comment, "order.comment", true},
    {"order.oca_name", Door::Order, Arg::OcaName, "order.oca_name", true},
    {"order.limit_price", Door::Order, Arg::Limit, "order.limit_price", false},
    {"order.stop_price", Door::Order, Arg::Stop, "order.stop_price", false},
    {"exit.id", Door::Exit, Arg::Id, "exit.id", true},
    {"exit.from_entry", Door::Exit, Arg::FromEntry, "exit.from_entry", true},
    {"exit.comment", Door::Exit, Arg::Comment, "exit.comment", true},
    {"exit.oca_name", Door::Exit, Arg::OcaName, "exit.oca_name", true},
    // Recorded on TradingView (2026-12-15): an infinite exit limit is admitted.
    {"exit.limit_price", Door::Exit, Arg::Limit, "exit.limit_price", false},
    // Recorded on TradingView (2026-12-15): a negative infinite offset acts as zero.
    {"exit.trail_offset", Door::Exit, Arg::TrailOffset, "exit.trail_offset", false},
    // Recorded on TradingView (2026-12-15): a negative infinite start is never reached.
    {"exit.trail_price", Door::Exit, Arg::TrailPrice, "exit.trail_price", false},
    // Recorded on TradingView (2026-12-15): either infinite profit is admitted.
    {"exit.profit_ticks", Door::Exit, Arg::Profit, "exit.profit_ticks", false},
    // Recorded on TradingView (2026-12-15): either infinite loss gives no stop.
    {"exit.loss_ticks", Door::Exit, Arg::Loss, "exit.loss_ticks", false},
    {"close.id", Door::Close, Arg::Id, "close.id", true},
    {"close.comment", Door::Close, Arg::Comment, "close.comment", true},
    {"close_token.id", Door::CloseToken, Arg::Id, "close.id", true},
    {"close_token.comment", Door::CloseToken, Arg::Comment, "close.comment", true},
    {"close_all.comment", Door::CloseAll, Arg::Comment, "close_all.comment", true},
    {"exit_cancel_bracket.exit_id", Door::BracketCancel, Arg::ExitId,
        "exit_cancel_bracket.exit_id", true},
    {"exit_cancel_bracket.from_entry", Door::BracketCancel, Arg::FromEntry,
        "exit_cancel_bracket.from_entry", true},
    {"exit_cancel_bracket.comment", Door::BracketCancel, Arg::Comment,
        "exit_cancel_bracket.comment", true},
    {"cancel.id", Door::Cancel, Arg::Id, "cancel.id", true},
};

const Placement placements[] = {Placement::Selected, Placement::Retained,
    Placement::Earlier, Placement::Ordinary, Placement::LegacyDropped};

const char* placement_name(Placement placement) {
    switch (placement) {
        case Placement::Selected: return "selected";
        case Placement::Retained: return "retained";
        case Placement::Earlier: return "earlier";
        case Placement::Ordinary: return "ordinary";
        case Placement::LegacyDropped: return "legacy_dropped";
    }
    return "unknown";
}

// expectation corrected: refusal -> return for earlier closes and cancels,
// because no command before the start reaches argument validation.
bool before_window(Placement placement) {
    return placement == Placement::Retained || placement == Placement::Earlier
        || placement == Placement::LegacyDropped;
}

bool is_selected(Placement placement) {
    return placement == Placement::Selected || placement == Placement::Retained
        || placement == Placement::Earlier;
}

int emission_bar(Placement placement) {
    if (placement == Placement::Retained) return 1;
    if (placement == Placement::Earlier || placement == Placement::LegacyDropped) return 0;
    return 2;
}

std::vector<Bar> feed(int count = 8) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i)
        bars.push_back({100.0, 101.0, 99.0, 100.0, 1000.0, kT0 + i * kMinute});
    return bars;
}

struct Raw {
    std::string id = "L", comment = "ok", oca_name = "group", from_entry = "L";
    std::string exit_id = "X";
    double limit = kNaN, stop = kNaN, trail_points = kNaN, trail_offset = kNaN;
    double trail_price = kNaN, profit = kNaN, loss = kNaN, qty = kNaN, percent = kNaN;
    int qty_type = -1;
};

void put_text(Raw& raw, Arg arg, const std::string& text) {
    switch (arg) {
        case Arg::Id: raw.id = text; return;
        case Arg::Comment: raw.comment = text; return;
        case Arg::OcaName: raw.oca_name = text; return;
        case Arg::FromEntry: raw.from_entry = text; return;
        case Arg::ExitId: raw.exit_id = text; return;
        default: CHECK(false); return;
    }
}

void put_number(Raw& raw, Arg arg, double number) {
    switch (arg) {
        case Arg::Limit: raw.limit = number; return;
        case Arg::Stop: raw.stop = number; return;
        case Arg::TrailPoints: raw.trail_points = number; return;
        case Arg::TrailOffset: raw.trail_offset = number; return;
        case Arg::TrailPrice: raw.trail_price = number; return;
        case Arg::Profit: raw.profit = number; return;
        case Arg::Loss: raw.loss = number; return;
        case Arg::Qty: raw.qty = number; return;
        case Arg::Percent: raw.percent = number; return;
        default: CHECK(false); return;
    }
}

class DoorHost final : public source::PineStrategyHost {
public:
    // The host exposes this accessor to derived classes only; the rows read it
    // from outside the class.
    using source::PineStrategyHost::signed_position_size;
    DoorHost(Door door, Placement placement, const Raw& raw, int oca_type = 0)
        : door_(door), placement_(placement), raw_(raw), oca_type_(oca_type) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 2.0;
        configure_pine_strategy(config);
        syminfo_mintick_ = 0.01;
        set_syminfo_metadata("qty_step", 0.01);
        if (placement == Placement::LegacyDropped)
            set_trade_start_time(kT0 + 10 * kMinute);
    }

    int attempted = 0;
    int returned = 0;
    int last_source_index = -1;

    void on_source_bar(const Bar&) override {
        last_source_index = bar_index_;
        if (bar_index_ != emission_bar(placement_)) return;
        ++attempted;
        switch (door_) {
            case Door::Entry:
                strategy_entry(raw_.id, true, raw_.limit, raw_.stop, raw_.qty,
                               raw_.comment, raw_.oca_name, oca_type_, raw_.qty_type); break;
            case Door::Close:
                strategy_close(raw_.id, raw_.comment, raw_.qty, raw_.percent, false); break;
            case Door::CloseToken:
                strategy_close(raw_.id, raw_.comment, raw_.qty, raw_.percent, false, 17); break;
            case Door::CloseAll: strategy_close_all(raw_.comment); break;
            case Door::Exit:
                // Give the text checks a waiting target below every low. Keep
                // the empty-id call targetless (matched ids have their own test).
                if (!raw_.id.empty()) strategy_order("L", true, 1, 80);
                strategy_exit(raw_.id, raw_.from_entry, raw_.limit, raw_.stop,
                              raw_.trail_points, raw_.trail_offset, raw_.trail_price,
                              raw_.percent, raw_.comment, raw_.qty, raw_.oca_name,
                              raw_.profit, raw_.loss); break;
            case Door::BracketCancel:
                if (!raw_.exit_id.empty()) strategy_order("L", true, 1, 80);
                strategy_exit_cancel_bracket(raw_.exit_id, raw_.from_entry, raw_.comment,
                                             raw_.percent, raw_.qty); break;
            case Door::Cancel: strategy_cancel(raw_.id); break;
            case Door::CancelAll: strategy_cancel_all(); break;
            case Door::Order:
                strategy_order(raw_.id, true, raw_.qty, raw_.limit, raw_.stop,
                               raw_.oca_name, oca_type_, raw_.comment); break;
        }
        ++returned;
    }

private:
    Door door_;
    Placement placement_;
    Raw raw_;
    int oca_type_;
};

bool begin_row(const char* label, Placement placement, const char* variant) {
    row_name = std::string(label) + "/" + placement_name(placement) + "/" + variant;
    if (!only_row.empty() && only_row != row_name) return false;
    ++rows_run;
    std::printf("ROW %s\n", row_name.c_str());
    return true;
}

bool begin_row(const Row& row, Placement placement, const char* variant) {
    return begin_row(row.label, placement, variant);
}

void run_and_check(DoorHost& host, Placement placement, const char* field,
                   const char* reason, bool invalid, bool default_fill = false,
                   const std::string& unsupported_argument = {}) {
    const auto bars = feed();
    if (is_selected(placement)) {
        pf_selected_window_config_v1 window{};
        window.struct_size = static_cast<std::uint32_t>(sizeof window);
        window.version = 1;
        window.start_ms = kT0 + 2 * kMinute;
        window.end_ms = kT0 + 8 * kMinute;
        CHECK(strategy_set_selected_window_v1(static_cast<BacktestEngine*>(&host), &window) == 0);
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    CHECK(host.attempted == 1);
    if (invalid) {
        CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
        CHECK(!host.last_error().empty());
        const std::string name(field);
        const bool unsupported = !unsupported_argument.empty();
        CHECK(std::string(run_failure_code_of(host))
              == (unsupported || name == "entry.qty" ? "pine_invalid_argument" : "strategy_value_invalid"));
        const auto dot = name.find('.');
        const std::string expected = name == "entry.qty"
            ? "{\"argument\":\"RE10024\",\"function\":\"strategy.entry\",\"rule\":\"must_be_positive\"}"
            : unsupported
            ? std::string("{\"argument\":\"") + unsupported_argument
                + "\",\"function\":\"strategy." + name.substr(0, dot)
                + "\",\"rule\":\"unsupported_combination\"}"
            : std::string("{\"field\":\"") + field + "\",\"reason\":\"" + reason + "\"}";
        CHECK(std::string(run_failure_args_of(host)) == expected);
        CHECK(run_failure_code_class(run_failure_value_of(host).code) == RunFailureClass::strategy);
        // Only a live call can fail, before it returns (derived, not measured).
        CHECK(host.returned == 0);
        CHECK(host.last_source_index == emission_bar(placement));
        CHECK(host.signed_position_size() == 0.0);
        CHECK(host.trade_count() == 0);
    } else {
        CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
        CHECK(host.last_error().empty());
        CHECK(run_failure_value_of(host).code == RunFailureCode::none);
        CHECK(host.returned == 1);
        CHECK(host.last_source_index == 7);
        if (is_selected(placement)) {
            pf_selected_window_counts_v1 counts{};
            counts.struct_size = static_cast<std::uint32_t>(sizeof counts);
            counts.version = 1;
            CHECK(strategy_selected_window_counts_v1(static_cast<BacktestEngine*>(&host), &counts) == 0);
            CHECK(counts.preroll_script_bars == 2);
            CHECK(counts.window_script_bars == 6);
        }
        if (default_fill) {
            // "What the script orders before it counts for nothing and isn't kept for later; from there on every bar counts."
            // Both start settings put these calls before the first eligible bar.
            // Rule 4: "strategy.order: its q, without that limit." The fixed default here is two.
            CHECK(host.signed_position_size() == (before_window(placement) ? 0.0 : 2.0));
        }
    }
}

struct TextCase { const char* name; std::string bytes; };

void argument_rows() {
    const TextCase bad[] = {
        {"overlong2", "\xc0\xaf"}, {"overlong3", "\xe0\x80\xaf"},
        {"overlong4", "\xf0\x80\x80\xaf"}, {"surrogate", "\xed\xa0\x80"},
        {"truncated2", "\xc2"}, {"truncated3", "\xe2\x82"},
        {"truncated4", "\xf0\x90\x80"}, {"above_unicode_max", "\xf4\x90\x80\x80"},
        {"above_f4", "\xf5\x80\x80\x80"}, {"lone_continuation", "\x80"},
        {"bad_continuation", "\xc2" "A"}, {"ff_byte", "\xff"},
        {"invalid_after_nul", std::string("ok\0", 3) + "\x80"},
    };
    const TextCase good[] = {
        {"empty", ""}, {"ascii", "valid"}, {"nul", std::string("ok\0end", 6)},
        {"utf8_boundaries", "\xc2\x80\xdf\xbf\xe0\xa0\x80\xed\x9f\xbf"
                            "\xee\x80\x80\xef\xbf\xbf\xf0\x90\x80\x80\xf4\x8f\xbf\xbf"},
    };
    for (const Row& row : admitted) {
        for (Placement placement : placements) {
            // expectation corrected: refusal -> 1 return for a malformed
            // selector. Rule 9: no lot and no matching order ("L" is valid).
            const bool must_fail = row.arg != Arg::FromEntry && !before_window(placement);
            if (row.text) {
                for (const auto& value : bad) {
                    if (!begin_row(row, placement, value.name)) continue;
                    Raw raw;
                    put_text(raw, row.arg, value.bytes);
                    DoorHost host(row.door, placement, raw);
                    run_and_check(host, placement, row.field, "invalid_unicode", must_fail);
                }
                for (const auto& value : good) {
                    if (!begin_row(row, placement, value.name)) continue;
                    Raw raw;
                    put_text(raw, row.arg, value.bytes);
                    DoorHost host(row.door, placement, raw);
                    // NUL remains text in a comment, but cannot be
                    // an ID/entry selector/OCA name used in composite keys.
                    const bool reserved = value.bytes.find('\0') != std::string::npos
                        && row.arg != Arg::Comment;
                    const std::string field(row.field);
                    const std::string argument = reserved ? field.substr(field.find('.') + 1)
                        : value.bytes.empty() ? row.empty_argument : "";
                    run_and_check(host, placement, row.field, "",
                                  must_fail && !argument.empty(), false, argument);
                }
            } else {
                for (const bool negative : {false, true}) {
                    if (!begin_row(row, placement, negative ? "-inf" : "+inf")) continue;
                    Raw raw;
                    put_number(raw, row.arg, negative ? -kInf : kInf);
                    DoorHost host(row.door, placement, raw);
                    // Recorded on TradingView (2026-12-15): infinite exit
                    // prices, distances and offsets are admitted.
                    // The resting parent stays below every bar.
                    // "What the script orders before it counts for nothing and isn't kept for later; from there on every bar counts."
                    // Derived from the locked text: an infinite opening price isn't given; no TradingView reading
                    run_and_check(host, placement, row.field, "", false,
                                  row.door == Door::Entry || row.door == Door::Order);
                    if (row.door == Door::Exit) {
                        CHECK(host.signed_position_size() == 0.0);
                        CHECK(host.trade_count() == 0);
                    }
                }
                if (begin_row(row, placement, "na")) {
                    Raw raw;
                    put_number(raw, row.arg, kNaN);
                    DoorHost host(row.door, placement, raw);
                    run_and_check(host, placement, row.field, "", false);
                }
            }
        }
    }
}

// Derived from the locked text: an infinite opening price isn't given; no TradingView reading
void entry_prices() {
    if (!begin_row("opening.prices", Placement::Ordinary, "infinite")) return;
    const auto path = row_name;
    auto bars = feed();
    bars[3].open = bars[3].high = 102;
    bars[4].low = 94;
    const auto check = [&](const char* name, Door door, double limit, double stop,
                           int bar, double price) {
        row_name = path + "/" + name;
        Raw call;
        call.limit = limit;
        call.stop = stop;
        call.qty = 1;
        call.comment = name;
        DoorHost host(door, Placement::Ordinary, call);
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
        CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
        const int count = host.report_trade_count();
        CHECK(count == 1);
        if (count != 1) {
            std::fprintf(stderr, "NOT COMPARED %s: expected one entry, got %d: %s\n",
                         row_name.c_str(), count, host.last_error().c_str());
            return;
        }
        const auto trade = host.get_report_trade(0);
        CHECK(trade.entry_id == call.id && trade.entry_comment == name);
        CHECK(trade.is_long && trade.qty == 1);
        CHECK(trade.entry_bar_index == bar && trade.entry_time == bars[bar].timestamp);
        CHECK(trade.entry_price == price);
    };
    check("long limit +inf", Door::Entry, kInf, kNaN, 3, 102);
    check("long limit -inf", Door::Entry, -kInf, kNaN, 3, 102);
    check("limit with stop +inf", Door::Order, 95, kInf, 4, 95);
    check("limit with stop -inf", Door::Order, 95, -kInf, 4, 95);
}

struct ExitHost : source::PineStrategyHost {
    int direction;
    const Raw& terms;

    ExitHost(int side, const Raw& call, double tick = 1, int slip = 0)
        : direction(side), terms(call) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.slippage = slip;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", direction > 0, kNaN, kNaN, 1);
        if (bar_index_ == 1)
            strategy_exit_with_leg_comments("X", "L", terms.limit, terms.stop,
                                            terms.trail_points, terms.trail_offset,
                                            terms.trail_price, 100, {}, kNaN, {},
                                            terms.profit, terms.loss, terms.comment, "SL", "TR");
        if (bar_index_ == 96 && signed_position_size() != 0) {
            strategy_cancel_all();
            strategy_close_all("deadline");
        }
    }
};

using Sale = std::tuple<std::int64_t, double, std::string>;

std::optional<Sale> book_exit(const std::vector<Bar>& bars, int direction, const Raw& terms,
                              double tick = 1, int slip = 0,
                              std::initializer_list<std::pair<const char*, double>> metadata = {}) {
    ExitHost host(direction, terms, tick, slip);
    for (const auto& [key, value] : metadata) host.set_syminfo_metadata(key, value);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    const auto count = host.closed_trade_count();
    CHECK(count == 1);
    if (count != 1) {
        std::fprintf(stderr, "NOT COMPARED %s: expected one sale, got %zu: %s\n",
                     row_name.c_str(), count, host.last_error().c_str());
        return std::nullopt;
    }
    const auto trade = host.closed_trade(0);
    CHECK(!trade.open_at_end);
    // "Market orders and stops are booked at the point's price plus the slippage, against the order."
    CHECK(trade.entry_price == bars[1].open + direction * slip * tick);
    CHECK(trade.is_long == (direction > 0));
    CHECK(trade.qty == 1);
    CHECK(trade.exit_comment == "deadline" || trade.exit_id == "X");
    return Sale{trade.exit_time, trade.exit_price, trade.exit_comment};
}

void counted_levels(int d) {
    auto bars = feed(98);
    const double open = bars[2].open;
    const auto sale = [&](const Raw& call) {
        return book_exit(bars, d, call, 0.25, 1, {{"pricescale", 100}, {"minmove", 25}});
    };
    Raw call;
    call.comment = "TP";
    // Recorded on TradingView (2026-12-15): an infinite profit of
    // either sign trades at the next open with slippage on both sides.
    const double slipped = open - d * 0.25;
    for (const double distance : {kInf, -kInf}) {
        call.profit = distance;
        CHECK(sale(call) == Sale(bars[2].timestamp, slipped, "TP"));
    }

    // Recorded on TradingView (2026-12-15): a limit or stop is counted
    // twice. With 25 units per tick the product can wrap before the cut.
    // "Limits have no slippage."
    call.profit = kNaN;
    call.limit = d * 0x1p57;
    CHECK(sale(call) == Sale(bars[2].timestamp, open, "TP"));
    call.limit = kNaN;
    call.profit = 0x1p59;
    CHECK(sale(call) == Sale(bars[2].timestamp, open, "TP"));
    call.profit = kNaN;
    call.stop = -d * 0x1p57;
    CHECK(sale(call) == Sale(bars[2].timestamp, slipped, "SL"));
    call.stop = kNaN;
    call.loss = 0x1p59;
    CHECK(sale(call) == Sale(bars[2].timestamp, slipped, "SL"));

    // Recorded on TradingView (2026-12-15): after the cut the second
    // count can reverse the sign again. A trail start uses only the first.
    call.loss = kNaN;
    call.limit = 0x1p62;
    CHECK(sale(call) == Sale(bars[97].timestamp, slipped, "deadline"));
    call.limit = kNaN;
    call.trail_price = 0x1p62;
    call.trail_offset = 0;
    CHECK(sale(call) == Sale(bars[2].timestamp, slipped, "TR"));
    call.trail_price = kNaN;
    call.trail_points = 0x1p59;
    CHECK(sale(call) == Sale(bars[2].timestamp, slipped, "TR"));

    // Rule 12a: "But if it lies hardly past a tick, it stands on that tick."
    // Rule 13: "at its own price, if the price stands exactly n ticks beyond it;"
    bars[2].high = 104;
    bars[2].low = 96;
    call.trail_points = kNaN;
    for (double delta : {2.0, 2.00000025, 2.125}) {
        call.limit = open + d * delta;
        const double price = open + d * (delta == 2.125 ? 2.25 : 2.0);
        CHECK(sale(call) == Sale(bars[2].timestamp, price, "TP"));
    }

    // Derived: an infinite limit or stop counts like a huge one, the second time too.
    // Above everything it is never reached, below everything it trades at the next open.
    const Sale never(bars[97].timestamp, slipped, "deadline");
    for (const double level : {kInf, -kInf}) {
        Raw limit, stop;
        limit.comment = "TP";
        limit.limit = stop.stop = level;
        CHECK(sale(limit) == (level > 0 ? never : Sale(bars[2].timestamp, open, "TP")));
        CHECK(sale(stop) == (level > 0 ? never : Sale(bars[2].timestamp, slipped, "SL")));
    }
}

void trail_sales() {
    for (bool trail_first : {true, false}) {
        if (!begin_row("exit.trail_sale", Placement::Ordinary,
                       trail_first ? "trail_first" : "stop_first"))
            continue;
        // Enter at 100. Jump past the start at 102 and turn down, or fall
        // through the fixed stop at 90 without reaching the start.
        auto bars = feed();
        if (trail_first) bars[2].open = bars[2].high = 104;
        const int stop_bar = trail_first ? 3 : 2;
        bars[stop_bar].low = 88;
        const auto path = row_name;
        Raw call;
        call.loss = 10;
        const auto sale = [&](const char* variant, double points, double offset) {
            row_name = path + "/" + variant;
            call.trail_points = points;
            call.trail_offset = offset;
            return book_exit(bars, 1, call);
        };

        // Recorded on TradingView (2026-12-15): an unbounded positive
        // offset leaves only the fixed stop working.
        const auto fixed = sale("unbounded offset", 2, kInf);
        CHECK(fixed == Sale(bars[stop_bar].timestamp, 90, "SL"));
        if (!fixed) continue;
        // Recorded on TradingView (2026-12-15): zero trades at the start
        // or the open beyond it. A stop reached first still trades.
        const auto zero = sale("zero offset", 2, 0);
        CHECK(zero == (trail_first ? Sale(bars[2].timestamp, bars[2].open, "TR") : *fixed));
        if (!zero) continue;
        // "From then on it keeps the best price it has looked at, and its stop lies the offset behind that, on the tick farther from the market."
        const auto& [time, price, text] = *zero;
        CHECK(sale("one tick", 2, 1) == Sale(time, price - (trail_first ? 1 : 0), text));
        // Recorded on TradingView (2026-12-15): a negative, missing or
        // negative infinite offset works like zero.
        CHECK(sale("negative offset", 2, -2) == *zero);
        CHECK(sale("missing offset", 2, kNaN) == *zero);
        CHECK(sale("negative infinite offset", 2, -kInf) == *zero);
        // Recorded on TradingView (2026-12-15): neither sign of infinite
        // trail distance starts the trail. The fixed stop still works.
        CHECK(sale("negative infinite points", -kInf, 1) == *fixed);
        CHECK(sale("positive infinite points", kInf, 1) == *fixed);
    }
}

void fractional_offsets(int d) {
    // Recorded on TradingView (2026-12-15): only whole ticks of the
    // offset count. Gap past the start, then turn back from the best.
    auto bars = feed();
    auto& turn = bars[2];
    turn.open = 100 + d * 5;
    turn.high = d > 0 ? 105 : 100;
    turn.low = d > 0 ? 100 : 95;
    Raw call;
    call.trail_points = 2;
    const auto check = [&](double offset, double long_stop, double short_stop) {
        call.trail_offset = offset;
        CHECK(book_exit(bars, d, call, 1) == Sale(turn.timestamp, d > 0 ? long_stop : short_stop, "TR"));
    };
    check(1.8, 104, 96);
    check(2.5, 103, 97);
    check(0.4, 105, 95);
    check(2, 103, 97);
}

void exit_distances() {
    const struct Side { int direction; const char* name; } sides[] = {
        {1, "long"}, {-1, "short"}
    };
    for (const auto& side : sides) {
        const int d = side.direction;
        auto bars = feed(98);
        const double entry = bars[1].open;
        const auto move = [&](int index, double change, double span) {
            auto& bar = bars[index];
            bar.open = bar.close = entry + d * change;
            bar.high = bar.open + span;
            bar.low = bar.open - span;
        };
        // Gap past the near stop, cross the wider stop, then recover.
        move(2, -6, 1);
        move(3, -8, 3);
        move(4, 4, 2);
        move(47, 16, 1);

        if (begin_row("exit.prices", Placement::Ordinary, side.name)) {
            counted_levels(d);
            const auto path = row_name;
            const double target = entry + d * 5;
            const double stop = entry - d * 10;
            const auto check = [&](const char* name, double limit, double fixed,
                                   double start, double profit, double loss,
                                   int bar, double price, const char* text) {
                row_name = path + "/" + name;
                Raw call;
                call.limit = limit;
                call.stop = fixed;
                call.trail_price = start;
                call.trail_offset = 1;
                call.profit = profit;
                call.loss = loss;
                call.comment = "TP";
                if (bar < 0) {
                    ExitHost host(d, call);
                    host.run(bars.data(), 40, "1", "1", false);
                    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
                    CHECK(host.live_position_size() == d);
                    CHECK(host.closed_trade_count() == 0);
                    return;
                }
                CHECK(book_exit(bars, d, call) == Sale(bars[bar].timestamp, price, text));
            };
            const double open = bars[2].open;
            // Recorded on TradingView (2026-12-15): on either side a positive
            // infinite stop or limit trades at the next open with its own
            // comment. A negative one is never reached. Other prices still work.
            check("stop +inf", kNaN, kInf, kNaN, kNaN, kNaN, 2, open, "SL");
            check("stop -inf", kNaN, -kInf, kNaN, kNaN, kNaN, -1, kNaN, "");
            check("limit +inf", kInf, kNaN, kNaN, kNaN, kNaN, 2, open, "TP");
            check("limit -inf", -kInf, kNaN, kNaN, kNaN, kNaN, -1, kNaN, "");
            check("stop +inf with limit", target, kInf, kNaN, kNaN, kNaN, 2, open, "SL");
            check("stop -inf with limit", target, -kInf, kNaN, kNaN, kNaN, 4, target, "TP");
            check("limit +inf with stop", kInf, stop, kNaN, kNaN, kNaN, 2, open, "TP");
            check("limit -inf with stop", -kInf, stop, kNaN, kNaN, kNaN, 3, stop, "SL");
            // Recorded on TradingView (2026-12-15): either infinite loss
            // leaves the finite stop to trade at its price.
            check("loss +inf with stop", kNaN, stop, kNaN, kNaN, kInf, 3, stop, "SL");
            check("loss -inf with stop", kNaN, stop, kNaN, kNaN, -kInf, 3, stop, "SL");
            // Recorded on TradingView (2026-12-15): a positive infinite
            // start runs from the call; a negative one never starts.
            // "The stop stands at the nearer of the fixed stop and the trail."
            check("start +inf", kNaN, stop, kInf, kNaN, kNaN, 2, open, "TR");
            check("start -inf", kNaN, stop, -kInf, kNaN, kNaN, 3, stop, "SL");
            // Recorded on TradingView (2026-12-15): infinite profit trades
            // at the next open, infinite loss never trades.
            check("profit +inf", kNaN, kNaN, kNaN, kInf, kNaN, 2, open, "TP");
            check("loss -inf", kNaN, kNaN, kNaN, kNaN, -kInf, -1, kNaN, "");
        }
        if (begin_row("exit.trail_price", Placement::Ordinary, side.name)) {
            fractional_offsets(d);
            // "profit, loss and trail_points count from the entry price of the exit's own lot, the price it was booked at."
            // "Market orders and stops are booked at the point's price plus the slippage, against the order."
            // "The scope is the open lots of the id, for close_all every lot."
            // The widest stop is never touched. The close goes at the next open (rule 3d).
            const auto path = row_name;
            const struct Stop { int loss, bar; double price; const char* comment; } stops[] = {
                {5, 2, bars[2].open, "SL"}, {10, 3, entry - d * 10, "SL"},
                {20, 97, bars[97].open, "deadline"}
            };
            for (const auto& [loss, bar, price, comment] : stops) {
                row_name = path + "/loss=" + std::to_string(loss);
                Raw call;
                call.loss = loss;
                const auto fixed = book_exit(bars, d, call);
                CHECK(fixed == Sale(bars[bar].timestamp, price, comment));
                if (!fixed) continue;
                call.trail_price = -kInf;
                call.trail_offset = 1;
                // Recorded on TradingView (2026-12-15): a negative infinite
                // start cannot change the fixed stop or the later close.
                CHECK(book_exit(bars, d, call) == *fixed);
            }
        }
        if (begin_row("exit.target", Placement::Ordinary, side.name)) {
            const auto path = row_name;
            const double stop = entry - d * 5;
            const auto opening = [&](const char* name, double level, double profit,
                                     double limit, const char* text) {
                row_name = path + "/" + name;
                Raw call;
                call.comment = "TP";
                call.stop = level;
                call.profit = profit;
                call.limit = limit;
                CHECK(book_exit(bars, d, call) == Sale(bars[2].timestamp, bars[2].open, text));
            };
            // "If only some prices are na, the others work."
            // "Market orders and stops are booked at the point's price plus the slippage, against the order."
            // The open crosses only the stop on either side.
            opening("stop alone", stop, kNaN, kNaN, "SL");
            opening("finite", stop, kNaN, entry + d * 5, "SL");
            // Recorded on TradingView (2026-12-15): either infinite profit
            // trades at the next open with its own comment on both sides.
            // Rule 13: "market before stop" also puts it ahead of a crossed stop.
            opening("positive profit", stop, kInf, kNaN, "TP");
            opening("negative profit", stop, -kInf, kNaN, "TP");
            opening("negative profit with wide stop", entry - d * 10, -kInf, kNaN, "TP");
        }
        if (begin_row("exit.limit_with_profit", Placement::Ordinary, side.name)) {
            // Recorded on TradingView (2026-12-15): the finite limit
            // keeps its price and text beside either infinite profit.
            const auto path = row_name;
            Raw call;
            call.comment = "limit";
            call.limit = entry + d * 5;
            for (double profit : {kInf, -kInf}) {
                row_name = path + "/profit=" + std::to_string(profit);
                call.profit = profit;
                CHECK(book_exit(bars, d, call) == Sale(bars[4].timestamp, call.limit, "limit"));
            }
        }
        if (begin_row("exit.loss_ticks", Placement::Ordinary, side.name)) {
            const auto path = row_name;
            for (const auto distance : {5, 15}) {
                row_name = path + "/limit=" + std::to_string(distance);
                Raw call;
                call.comment = "TP";
                call.limit = entry + d * distance;
                const auto target = book_exit(bars, d, call);
                const auto& bar = bars[distance == 5 ? 4 : 47];
                // Rule 13: "at its own price, if the price stands exactly n ticks beyond it;"
                // "at the price here, if that is further beyond it;"
                CHECK(target == Sale(bar.timestamp, distance == 5 ? call.limit : bar.open, "TP"));
                if (!target) continue;
                for (double loss : {kInf, -kInf}) {
                    call.loss = loss;
                    // Recorded on TradingView (2026-12-15): an infinite
                    // loss of either sign leaves the limit working alone.
                    CHECK(book_exit(bars, d, call) == *target);
                }
            }
        }
    }
}

struct PairedLimits final : ExitHost {
    using ExitHost::ExitHost;

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true, kNaN, kNaN, 2);
        if (bar_index_ != 1) return;
        strategy_exit_with_leg_comments("far", "L", terms.limit, kNaN, kNaN, kNaN,
                                        kNaN, kNaN, "profit", 1, {}, terms.profit, kNaN, "limit");
        strategy_exit("near", "L", 105, kNaN, kNaN, kNaN, kNaN, kNaN, "near", 1);
    }
};

void competing_limits() {
    if (!begin_row("exit.limit_with_profit", Placement::Ordinary, "near_first")) return;
    // Recorded on TradingView (2026-12-15): a finite limit survives
    // an infinite profit, so another exit can trade first.
    // Our two units reach the nearer and farther prices on separate bars.
    auto bars = feed();
    bars[3].high = 106;
    bars[4].high = 111;
    Raw call;
    call.limit = 110;
    call.profit = kInf;
    PairedLimits host(1, call);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    const auto count = host.closed_trade_count();
    // "Its claim is the plan, at most what the plans before it in the list leave of the lot."
    CHECK(count == 2);
    if (count != 2) {
        std::fprintf(stderr, "NOT COMPARED %s: expected two sales, got %zu: %s\n",
                     row_name.c_str(), count, host.last_error().c_str());
        return;
    }
    const auto near = host.closed_trade(0);
    const auto far = host.closed_trade(1);
    // Rule 13: "at its own price, if the price stands exactly n ticks beyond it;"
    // Recorded on TradingView (2026-12-15): each reached limit carries
    // its own profit comment, even beside an infinite profit distance.
    CHECK(near.exit_id == "near" && near.qty == 1 && near.exit_comment == "near");
    CHECK(near.exit_time == bars[3].timestamp && near.exit_price == 105);
    CHECK(far.exit_id == "far" && far.qty == 1 && far.exit_comment == "limit");
    CHECK(far.exit_time == bars[4].timestamp && far.exit_price == call.limit);
}

void unchanged_rows() {
    const Row rows[] = {
        {"entry.qty_default", Door::Entry, Arg::Qty, "entry.qty", false},
        {"order.qty_cancel_default", Door::Order, Arg::Qty, "order.qty", false},
        {"exit.qty", Door::Exit, Arg::Qty, "exit.qty", false},
        {"exit.qty_percent", Door::Exit, Arg::Percent, "exit.qty_percent", false},
        {"exit_cancel_bracket.qty", Door::BracketCancel, Arg::Qty, "exit.qty", false},
        {"exit_cancel_bracket.qty_percent", Door::BracketCancel, Arg::Percent,
            "exit.qty_percent", false},
        {"close.qty", Door::Close, Arg::Qty, "close.qty", false},
        {"close.qty_percent", Door::Close, Arg::Percent, "close.qty_percent", false},
        {"close_token.qty", Door::CloseToken, Arg::Qty, "close.qty", false},
        {"close_token.qty_percent", Door::CloseToken, Arg::Percent, "close.qty_percent", false},
        {"exit.stop_price_pinned", Door::Exit, Arg::Stop, "exit.stop_price", false},
        {"exit.trail_points_pinned", Door::Exit, Arg::TrailPoints, "exit.trail_points", false},
        {"order.qty_ordinary", Door::Order, Arg::Qty, "order.qty", false},
    };
    for (const Row& row : rows) {
        for (Placement placement : placements) {
            for (int shape = 0; shape < 3; ++shape) {
                const char* variant = shape == 0 ? "na" : shape == 1 ? "+inf" : "-inf";
                if (!begin_row(row, placement, variant)) continue;
                Raw raw;
                put_number(raw, row.arg, shape == 0 ? kNaN : shape == 1 ? kInf : -kInf);
                const bool cancel_order = row.door == Door::Order
                    && std::string(row.label) == "order.qty_cancel_default";
                DoorHost host(row.door, placement, raw, cancel_order ? 1 : 0);
                const bool default_fill = row.door == Door::Entry || cancel_order
                    || (row.door == Door::Order && shape == 0);
                run_and_check(host, placement, row.field, "", false, default_fill);
            }
        }
    }
    for (Door door : {Door::CloseAll, Door::CancelAll}) {
        const Row row{door == Door::CloseAll ? "close_all" : "cancel_all",
                      door, Arg::None, "", false};
        for (Placement placement : placements) {
            if (!begin_row(row, placement, "no_values")) continue;
            DoorHost host(door, placement, Raw{});
            run_and_check(host, placement, "", "", false);
        }
    }
}

void entry_qty_rows() {
    const Row row{"entry.qty", Door::Entry, Arg::Qty, "entry.qty", false};
    const struct QtyCase {
        const char* name;
        double value;
        int qty_type;
        bool invalid;
        bool default_fill;
    } cases[] = {
        {"above_max", 1000000000001.0, -1, true, false},
        {"tv_above_max", 1000001000000.0, -1, true, false},
        {"1e13", 1e13, -1, true, false},
        // Recorded on TradingView: 1e20 units stop the script.
        {"1e20", 1e20, -1, true, false},
        // expectation corrected: RE10024 -> no failure, because TradingView drops this order
        // and the script runs on (recorded for 1e100 to 1e307 units).
        {"1e307", 1e307, -1, false, false},
        {"fixed_1e13", 1e13, static_cast<int>(QtyType::FIXED), true, false},
        {"negative", -1.0, -1, true, false},
        {"negative_1e13", -1e13, -1, true, false},
        {"at_max", 1000000000000.0, -1, false, false},
        {"small_positive", 0.01, -1, false, false},
        {"zero", 0.0, -1, false, false},
        {"tiny", 1e-9, -1, false, false},
        {"cash_1e13", 1e13, static_cast<int>(QtyType::CASH), false, false},
        // At full margin, 1e6 * 1e13 / 100 at 100 gives 1e15 whole units.
        {"percent_1e13", 1e13, static_cast<int>(QtyType::PERCENT_OF_EQUITY), true, false},
        {"na", kNaN, -1, false, true},
        {"+inf", kInf, -1, false, true},
        {"-inf", -kInf, -1, false, true},
    };
    for (Placement placement : placements) {
        const bool must_fail = !before_window(placement);
        for (const auto& value : cases) {
            if (!begin_row(row, placement, value.name)) continue;
            Raw raw;
            put_number(raw, row.arg, value.value);
            raw.qty_type = value.qty_type;
            DoorHost host(row.door, placement, raw);
            run_and_check(host, placement, row.field, "",
                          value.invalid && must_fail, value.default_fill);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--only") only_row = argv[2];
    else if (argc != 1) {
        std::printf("usage: test_value_admission_doors [--only <exact row label>]\n");
        return 2;
    }
    argument_rows();
    entry_prices();
    trail_sales();
    exit_distances();
    competing_limits();
    unchanged_rows();
    entry_qty_rows();
    CHECK(rows_run > 0);
    // Pin the full authored population as well as each individual row. The
    // order.comment row is 5 placements of 13 invalid and 4 valid texts: 85.
    // expectation corrected: 1939 -> 2024, because close_all.comment adds as many.
    // entry.qty adds 5 placements of 17 quantity cases: 85.
    // One opening table, two trail paths, five comparisons per side and a competing exit.
    // Derived from the general path (no special case); no TradingView reading; internal: no visible output
    // expectation corrected: 2024 -> 2054, because a withdrawn bracket has its two sizes
    // now: 5 placements of 3 numbers for each, 30.
    if (only_row.empty()) CHECK(rows_run == 2054);
    else CHECK(rows_run == 1);
    std::printf("%d rows, %d checks, %d failures\n", rows_run, checks, failures);
    return failures == 0 ? 0 : 1;
}
