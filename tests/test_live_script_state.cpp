#include <pineforge/checked_settings.hpp>
#include <pineforge/drawing.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// With calc_on_every_tick a live bar is calculated at every marked price and once more at its
// close. Each of these calculations starts from the script as the bar before left it, as on
// TradingView: "Pine restores `var` to the end of the preceding bar and keeps `varip`"
// (docs/order-machine.md). So a counter of bars counts bars and not calculations. An order that
// was sent stays sent, and so does a requested value that a trade brought in between. The prices
// are made up.

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000, start = 1'893'456'000'000;
constexpr int warm = 2, live = 2, marks = 3;
constexpr double warmup[warm] = {100, 102};                                 // the closes of two bars
constexpr double trades[live][marks] = {{104, 101, 106}, {108, 103, 110}};  // two live bars
constexpr int each = marks + 1;  // the calculations of a live bar: its marks and its close

// What a script keeps from bar to bar. A generated strategy puts it aside and back as one piece.
struct Kept {
    int bars = 0;                     // var int bars = 0
    struct { int bars = 0; } object;  // a field of an object in a var
    std::vector<double> closes;       // var array<float> closes
    Series<double> price;             // price = close, read as price[1]
    ta::SMA average{2};
    DrawingArena<LabelRec> labels{50};  // label.new() at every calculation
    double requested = 0;             // request.security on the chart's own timeframe
};

struct Read {
    bool first, last;  // barstate.isnew, barstate.isconfirmed
    double close;
    Kept kept;
    double average, position;
};

struct Script final : source::PineStrategyHost {
    const bool every_mark;
    Kept kept, aside;
    int calculations = 0;  // varip int calculations = 0
    int times_aside = 0;
    std::vector<Read> reads;

    explicit Script(bool every) : every_mark(every) {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_mintick(1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void snapshot_script_state() override {
        ++times_aside;
        aside = kept;
    }
    void restore_script_state() override { kept = aside; }
    void commit_script_state() override { aside = kept; }

    void configure_security_evaluators() override {
        register_security_eval(0, input_tf_, input_tf_, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { kept.requested = bar.close; }

    void on_source_bar(const Bar& bar) override {
        ++calculations;
        ++kept.bars;
        ++kept.object.bars;
        kept.closes.push_back(bar.close);
        pf_label_new(kept.labels, pine_bar_index(), bar.close, "bar");
        double average = 0;
        if (history_advances_new_bar()) {
            kept.price.push(bar.close);
            average = kept.average.compute(bar.close);
        } else {
            kept.price.update(bar.close);
            average = kept.average.recompute(bar.close);
        }
        reads.push_back({is_first_tick(), is_last_tick(), bar.close, kept, average,
                         signed_position_size()});
        // The second mark of the first live bar. No other calculation sends the order again.
        if (every_mark && calculations == warm + 2) strategy_entry("A", true);
    }
};
}  // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t handle, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t size) {
    return pineforge::checked_settings::boundary(error, size, [&] {
        const auto* script = dynamic_cast<Script*>(static_cast<pineforge::BacktestEngine*>(handle));
        const std::string every = script && script->every_mark ? "true" : "false";
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + every +
            ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}", json, capacity, required);
    });
}

namespace {
int failures = 0;

void expect(const std::string& where, const char* what, double wanted, double got) {
    if (got == wanted) return;
    ++failures;
    std::cerr << "FAIL " << where << ": " << what << ": expected " << wanted << ", got " << got << '\n';
}

// The warmup at once, then each trade with its mark, then the end of the last bar.
bool play(Script& script) {
    std::vector<Bar> bars;
    for (const double price : warmup)
        bars.push_back({price, price, price, price, 1,
                        start + minute * static_cast<std::int64_t>(bars.size())});
    std::int64_t open = start + warm * minute;
    // A mark before the first trade says that this feed sends marks.
    bool ok = script.stream_begin(bars.data(), warm, "1", "1")
        && script.stream_push_calculation(warmup[warm - 1], open);
    std::uint64_t sequence = 0;
    for (const auto& prices : trades) {
        std::int64_t time = open;
        for (const double price : prices) {
            time += 1000;
            ok = ok && script.stream_push_tick({time, ++sequence, price, 1})
                && script.stream_push_calculation(price, time);
        }
        open += minute;
    }
    return ok && script.stream_advance_time(open) && script.stream_end(false)
        && script.last_error().empty();
}

// Whatever was calculated on this bar before, the script counts the bar once.
void check(const std::string& where, const Read& read, int bar, double price, double before) {
    expect(where, "NOT COMPARED: close", price, read.close);
    expect(where, "var", bar + 1, read.kept.bars);
    expect(where, "field of an object", bar + 1, read.kept.object.bars);
    expect(where, "size of an array", bar + 1, static_cast<double>(read.kept.closes.size()));
    expect(where, "last element of the array", price, read.kept.closes.back());
    // One label for each bar, and no trace of the others: a long live run doesn't grow with its trades.
    expect(where, "standing labels", bar + 1, static_cast<double>(read.kept.labels.order().size()));
    expect(where, "labels ever numbered", bar + 1, read.kept.labels.size());
    expect(where, "series", price, read.kept.price[0]);
    if (bar == 0) return;
    expect(where, "series one bar back", before, read.kept.price[1]);
    expect(where, "average of two closes", (before + price) / 2, read.average);
}
}  // namespace

int main() {
    Script every(true), alone(false);
    for (auto* script : {&every, &alone}) {
        if (play(*script)) continue;
        std::cerr << "NOT COMPARED: expected a live run without an error, got '" << script->last_error() << "'\n";
        return 1;
    }
    if (every.reads.size() != warm + live * each || alone.reads.size() != warm + live) {
        std::cerr << "NOT COMPARED: expected " << warm + live * each << " and " << warm + live
                  << " calculations, got " << every.reads.size() << " and " << alone.reads.size() << '\n';
        return 1;
    }
    double before = 0;
    for (int bar = 0; bar < warm; ++bar) {
        const std::string where = "bar " + std::to_string(bar) + ", warmup";
        check(where, every.reads[bar], bar, warmup[bar], before);
        check(where, alone.reads[bar], bar, warmup[bar], before);
        before = warmup[bar];
    }
    for (int number = 0; number < live; ++number) {
        const int bar = warm + number;
        const double last = trades[number][marks - 1];
        const auto* reads = &every.reads[warm + number * each];
        for (int at = 0; at < each; ++at) {
            const bool closing = at == marks;
            const std::string where = "bar " + std::to_string(bar)
                + (closing ? std::string(", close") : ", mark " + std::to_string(at + 1));
            check(where, reads[at], bar, closing ? last : trades[number][at], before);
            expect(where, "barstate.isnew", at == 0, reads[at].first);
            expect(where, "barstate.isconfirmed", closing, reads[at].last);
        }
        // The same trades, calculated at the close alone.
        const auto& read = alone.reads[bar];
        const std::string where = "bar " + std::to_string(bar) + ", calculated at the close alone";
        check(where, read, bar, last, before);
        expect(where, "requested value", read.kept.requested, reads[marks].kept.requested);
        before = last;
    }
    // One calculation for each closed bar and four for each live one: a varip keeps them all.
    expect("every mark", "varip", warm + live * each, every.calculations);
    // The order goes out at the second mark of the first live bar and fills at the third.
    for (int at = 0; at < warm + live * each; ++at)
        expect("calculation " + std::to_string(at + 1), "position", at < warm + 2 ? 0 : 1,
               every.reads[at].position);
    // Nothing of a script that calculates at the close alone is ever put aside. So the check
    // number that a ledger keeps of it can't move.
    expect("calculated at the close alone", "times put aside", 0, alone.times_aside);
    return failures ? 1 : 0;
}
