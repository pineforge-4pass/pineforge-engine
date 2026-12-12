#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>

namespace {
using namespace pineforge;
using Config = source::PineStrategyConfig;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr double mid = 64, tick = 1, stop = mid - 4 * tick;
constexpr double held = 3, own = 1;

Config funded() {
    Config c;
    c.initial_capital = mid * 160;
    c.pyramiding = 0;
    c.default_qty_type = static_cast<int>(QtyType::FIXED);
    c.default_qty_value = own;
    c.margin_long = c.margin_short = 100;
    c.commission_value = 0;
    c.slippage = 0;
    return c;
}

Config close_only_stop() {
    auto c = funded();
    c.initial_capital = mid * 16;
    c.pyramiding = 1;
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = 150;
    return c;
}

class Book final : public source::PineStrategyHost {
public:
    using Calls = void (*)(Book&);
    Book(const Config& config, Calls calls) : calls_(calls) {
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 1);
    }

    void play() {
        const Bar flat{mid, mid, mid, mid, 1, 0};
        const Bar sweep{mid, mid + tick, stop - tick, mid, 1, 0};
        std::array<Bar, 4> bars{flat, flat, sweep, flat};
        for (std::size_t i = 0; i < bars.size(); ++i)
            bars[i].timestamp = (static_cast<std::int64_t>(i) + 1) * 900'000;
        run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        position.at(static_cast<std::size_t>(i)) = live_position_size();
        if (i == 0) strategy_entry("held", true, na, na, held);
        if (i == 1) calls_(*this);
    }

    void turn() { strategy_entry("turn", false, na, stop); }

    void guard(double level) {
        strategy_exit_with_leg_comments("guard", "held", na, level, na, na, na,
            100, "bracket", na, "", na, na, std::nullopt, "loss");
    }

    std::array<double, 4> position{na, na, na, na};
private:
    Calls calls_;
};

enum class Match { same, different, not_compared };

// Signed quantity gives the opening side. An empty exit id means the lot
// is still open, with its last bar and price supplied by the report mark.
struct Lot {
    const char* from;
    const char* to;
    double units;
    int entry_bar, exit_bar;
    double entry_price, exit_price;
    const char* signal;
};

const std::string& signal(const Trade& t) {
    return t.entry_comment.empty() ? t.entry_id : t.entry_comment;
}

bool matches(const Trade& t, const Lot& w) {
    return t.entry_id == w.from && t.exit_id == w.to && signal(t) == w.signal
        && t.is_long == (w.units > 0) && t.qty == std::abs(w.units)
        && t.entry_bar_index == w.entry_bar && t.exit_bar_index == w.exit_bar
        && t.entry_price == w.entry_price && t.exit_price == w.exit_price
        && t.open_at_end == (*w.to == '\0');
}

Match trades(Book& b, double end, std::initializer_list<Lot> lots) {
    b.play();
    const auto& error = b.last_error();
    for (std::size_t i = 0; i < b.position.size(); ++i) {
        if (!error.empty() || !std::isfinite(b.position[i])) {
            std::fprintf(stderr, "NOT COMPARED: expected completed bar %zu and no error; "
                         "position=%g error='%s'\n", i, b.position[i], error.c_str());
            return Match::not_compared;
        }
    }
    if (b.position[1] != held) {
        std::fprintf(stderr, "NOT COMPARED: expected %g held at send, got %g\n",
                     held, b.position[1]);
        return Match::not_compared;
    }

    // The number of lots is itself an outcome: a single combined short
    // and two separate shorts can have the same final position.
    const int count = b.report_trade_count();
    bool ok = count == static_cast<int>(lots.size()) && b.live_position_size() == end;
    int i = 0;
    for (const auto& w : lots) {
        if (i < count && !matches(b.get_report_trade(i), w)) ok = false;
        ++i;
    }
    if (ok) return Match::same;
    std::fprintf(stderr, "position expected %g, got %g; report rows expected %zu, got %d\n",
                 end, b.live_position_size(), lots.size(), count);
    for (const auto& w : lots) {
        std::fprintf(stderr, "  expected %s (%s) -> %s, units %g, bars %d/%d, prices %g/%g\n",
                     w.from, w.signal, *w.to ? w.to : "open", w.units,
                     w.entry_bar, w.exit_bar, w.entry_price, w.exit_price);
    }
    for (int j = 0; j < count; ++j) {
        const Trade t = b.get_report_trade(j);
        std::fprintf(stderr, "  got %s (%s) -> %s, units %g, bars %d/%d, prices %g/%g\n",
                     t.entry_id.c_str(), signal(t).c_str(),
                     t.open_at_end ? "open" : t.exit_id.c_str(), t.is_long ? t.qty : -t.qty,
                     t.entry_bar_index, t.exit_bar_index, t.entry_price, t.exit_price);
    }
    return Match::different;
}

void entry_first(Book& b) {
    b.turn();
    b.guard(stop);
}

Match exit_first_result(Book& b, double level) {
    return trades(b, -(held + own), {
        {"held", "guard", held, 1, 2, mid, level, "held"},
        {"turn", "", -(held + own), 2, 3, stop, mid, "turn"},
    });
}

// Derived from the order model's rules for two stops reached at one point; synthetic bars, no values from a TradingView recording.
Match R1() {
    Book b(funded(), entry_first);
    return trades(b, -(held + own), {
        {"held", "turn", held, 1, 2, mid, stop, "held"},
        {"turn", "", -own, 2, 3, stop, mid, "turn"},
        {"guard", "", -held, 2, 3, stop, mid, "loss"},
    });
}

Match C1() {
    Book b(funded(), [](Book& s) {
        s.guard(stop);
        s.turn();
    });
    return exit_first_result(b, stop);
}

Match C2() {
    Book b(funded(), [](Book& s) {
        s.turn();
        s.guard(stop + tick);
    });
    return exit_first_result(b, stop + tick);
}

Match R2() {
    // At the send close the long is at cost. Its three units fit, but
    // the default 150% request cannot fund the opening part of the turn.
    Book b(close_only_stop(), entry_first);
    return trades(b, -held, {
        {"held", "turn", held, 1, 2, mid, stop, "held"},
        {"guard", "", -held, 2, 3, stop, mid, "loss"},
    });
}

struct Row {
    int slice;
    const char* name;
    Match (*check)();
};

constexpr int kSliceCount = 4;
constexpr Row rows[] = {
    {1, "R1 entry first", R1},
    {2, "C1 exit first", C1},
    {3, "C2 exit one tick nearer", C2},
    {4, "R2 close-only entry first", R2},
};
} // namespace

int main(int argc, char** argv) {
    int slice = 0;
    if (argc != 1) {
        if (argc != 3 || std::strcmp(argv[1], "--slice") != 0
            || std::strlen(argv[2]) != 3
            || argv[2][0] < '1' || argv[2][0] > '0' + kSliceCount
            || argv[2][1] != '/' || argv[2][2] != '0' + kSliceCount) {
            std::fprintf(stderr, "NOT COMPARED: expected --slice I/%d, got %d arguments: %s %s\n",
                         kSliceCount, argc - 1, argc > 1 ? argv[1] : "", argc > 2 ? argv[2] : "");
            return 2;
        }
        slice = argv[2][0] - '0';
    }
    // Each invocation runs one row. Without arguments the helper's
    // registration selects the first row (R1).
    for (const auto& row : rows) {
        if (slice != 0 && row.slice != slice) continue;
        const Match result = row.check();
        if (result == Match::not_compared) {
            std::fprintf(stderr, "NOT COMPARED %s: see setup values above\n", row.name);
            return 2;
        }
        std::printf("%s %s\n", result == Match::same ? "PASS" : "FAIL", row.name);
        return result == Match::same ? 0 : 1;
    }
    std::fprintf(stderr, "NOT COMPARED: expected a row for slice %d, got none\n", slice);
    return 2;
}
