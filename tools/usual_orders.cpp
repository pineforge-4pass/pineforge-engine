// usual_orders [<kind> <bars>]
//
// Strategies of the usual kinds over one-minute bars that are made here. The libraries can be
// compiled from counts that are taken while they run (cmake/PineForgeProfile.cmake):
//
//   hold      bought once and kept
//   far       one limit far below the price, which waits for the whole run
//   cross     turns where a fast average crosses a slow one
//   rest      turns there, too, and behind each entry a profit and a stop simply wait
//   turn      turns on every bar
//   bracket   bought when flat, with a profit, a stop and a trail behind it
//   ladder    eight limits below the price, all closed after fifty bars
//   reprice   one limit that moves with every bar, on the side that the book calls for
//   exits     a profit and a stop, both sent anew on every bar, now with the same price and
//             now with another one
//   margin    sold for all the money there is, so the broker closes when the price climbs
//   script    a compiled script, if one is linked in
//
// The compiler puts a way that none of them takes aside, so what real programs do should
// stand in here: some pay a fee and some don't, some leave the report to the engine.
//
// Without arguments all of them run, over 20,000 bars each. A line for each says how many
// trades it closed, what the run made, and a sum over the whole report, so that the
// reports of two libraries can be compared.
#include <pineforge/native_host.hpp>
#include <pineforge/native_toolkit.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// What every compiled script brings. Weak, because there may be none.
extern "C" {
[[gnu::weak]] void* strategy_create(const char* params);
[[gnu::weak]] void strategy_free(void* script);
[[gnu::weak]] void run_backtest(void* script, pineforge::Bar* bars, int count, pineforge::ReportC* out);
}

namespace {

namespace no = pineforge::native_order;
namespace tk = pineforge::native_toolkit;

no::Request order(no::OrderIntent what, const char* label, no::Trigger trigger = no::Market{}) {
    no::Request request{what, label, "usual"};
    request.trigger = trigger;
    return request;
}

no::Request leg(const char* label, no::Trigger trigger, double away, bool ticks) {
    auto request = order(no::Reduce{no::OwnerOpenedUnits{}}, label, trigger);
    request.anchor = no::FromOwnerFill{away, ticks};
    return request;
}

class Usual : public pineforge::NativeStrategyHost {
public:
    explicit Usual(std::string kind) : kind_(std::move(kind)) {}

private:
    std::string kind_;
    int bars_ = 0;
    double fast_ = 0.0;
    double slow_ = 0.0;
    double side_ = 0.0;
    double bought_ = 0.0;
    std::uint64_t pair_ = 0;
    std::optional<tk::BracketReceipt> legs_;
    std::optional<tk::OrderBook<std::string>> book_;

    void on_native_run_begin() override {
        bars_ = 0;
        fast_ = slow_ = side_ = 0.0;
        legs_.reset();
        book_.emplace(*this);
    }

    void on_native_bar(const pineforge::Bar& bar, const pineforge::NativeDecisionContext&) override {
        ++bars_;
        const double held = physical_position().signed_units;
        if (kind_ == "hold") {
            if (bars_ == 1) submit(order(no::Transact{1.0}, "in"));
        } else if (kind_ == "far") {
            if (bars_ == 1) submit(order(no::Transact{1.0}, "in", no::Limit{0.5 * bar.close}));
        } else if (kind_ == "cross" || kind_ == "rest") {
            fast_ += (bar.close - fast_) / (bars_ == 1 ? 1.0 : 10.0);
            slow_ += (bar.close - slow_) / (bars_ == 1 ? 1.0 : 40.0);
            const double side = fast_ > slow_ ? 1.0 : -1.0;
            if (bars_ > 40 && side != side_) turn_to(side, held, bar.close);
        } else if (kind_ == "turn") {
            // Three ways to turn: closed and opened anew, twice the units, a named target.
            const double side = held > 0.0 ? -1.0 : 1.0;
            if (held == 0.0 || bars_ % 3 == 0) turn_to(side, held, bar.close);
            else if (bars_ % 3 == 1) submit(order(no::Transact{-2.0 * held}, "turn"));
            else submit(order(no::ReverseTo{-held}, "turn"));
        } else if (kind_ == "bracket") {
            if (held == 0.0) enter_with_legs();
        } else if (kind_ == "ladder") {
            if (bars_ % 50 == 1) {
                cancel_all();
                submit(order(no::Flatten{}, "out"));
                for (int step = 1; step <= 8; ++step)
                    submit(order(no::Transact{1.0}, "step", no::Limit{bar.close - 0.03 * step}));
            }
        } else if (kind_ == "reprice") {
            if (held > 0.0) book_->submit_or_replace("out", order(no::Reduce{no::ExplicitUnits{held}}, "out", no::Limit{bar.close + 0.05}));
            else book_->submit_or_replace("in", order(no::Transact{1.0}, "in", no::Limit{bar.close - 0.05}));
        } else if (kind_ == "exits") {
            if (held == 0.0) {
                const auto entry = submit(order(no::Transact{1.0}, "in"));
                if (entry.handle) pair_ = entry.handle->incarnation;
                bought_ = bar.close;
            } else {
                // For four bars the prices stay, for the next four each bar has another one.
                const double moved = bars_ % 8 < 4 ? 0.0 : 0.01 * (bars_ % 2);
                send_exit("profit", 1, no::Limit{bought_ + 0.60 + moved}, held);
                send_exit("stop", 2, no::Stop{bought_ - 0.40 + moved}, held);
            }
        } else if (kind_ == "margin") {
            if (held == 0.0) submit(order(no::Sized{no::Side::Short, no::EquityFraction{1.0}}, "in"));
        }
    }

    // What is held is closed, one unit is opened on the other side. With `rest` a profit and a
    // stop wait behind the entry, one per cent away; a turn takes them back.
    void turn_to(double side, double held, double price) {
        side_ = side;
        if (legs_ && legs_->take_profit) cancel(*legs_->take_profit);
        if (legs_ && legs_->stop_loss) cancel(*legs_->stop_loss);
        legs_.reset();
        if (held != 0.0) submit_market(order(no::Flatten{}, "out"));
        const auto entry = submit_market(order(no::Transact{side}, "in"));
        if (kind_ != "rest" || !entry.handle) return;
        const double away = 0.01 * price * side;
        tk::BracketSpec legs;
        legs.parent = *entry.handle;
        legs.take_profit = leg("profit", no::Limit{0.0}, away, /*ticks=*/false);
        legs.stop_loss = leg("stop", no::Stop{0.0}, -away, /*ticks=*/false);
        legs_ = tk::submit_bracket(*this, legs);
    }

    void enter_with_legs() {
        const auto entry = submit(order(no::Transact{1.0}, "in"));
        if (!entry.handle) return;
        no::Trail ride;
        ride.ticks = no::TrailTicks{15.0};
        tk::BracketSpec legs;
        legs.parent = *entry.handle;
        legs.take_profit = leg("profit", no::Limit{0.0}, 60.0, /*ticks=*/true);
        legs.stop_loss = leg("stop", no::Stop{0.0}, -40.0, /*ticks=*/true);
        legs.trail = leg("trail", ride, 20.0, /*ticks=*/true);
        tk::submit_bracket(*this, legs);
    }

    // The one of the pair that trades ends the other. A refused one ends the run.
    void send_exit(const char* label, std::int64_t which, no::Trigger trigger, double units) {
        auto request = order(no::Reduce{no::ExplicitUnits{units}}, label, trigger);
        request.group = no::Member{pair_, which};
        if (!book_->submit_or_replace(label, request)) throw std::runtime_error(std::string(label) + " was refused");
    }
};

// The price climbs and falls in long legs of a cent a bar, with noise on every bar.
std::vector<pineforge::Bar> made(int count) {
    std::vector<pineforge::Bar> bars;
    std::uint64_t state = 88172645463325252ull;
    const auto draw = [&](unsigned below) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<int>(static_cast<unsigned>(state >> 33) % below);
    };
    int before = 20000;
    for (int i = 0; i < count; ++i) {
        const int leg = i % 256;
        const int close = 20000 + (leg < 128 ? leg : 256 - leg) + draw(17) - 8;
        const int high = std::max(before, close) + draw(6);
        const int low = std::min(before, close) - draw(6);
        bars.push_back({before / 100.0, high / 100.0, low / 100.0, close / 100.0, 100.0 + draw(900),
                        1704067200000 + std::int64_t{i} * 60000});
        before = close;
    }
    return bars;
}

pineforge::NativeRunSpec spec_for(const std::string& kind) {
    pineforge::NativeRunSpec spec;
    spec.identity.session_key = "usual-orders";
    spec.identity.run_number = 1;
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "crypto";
    spec.currency = "USDT";
    spec.basecurrency = "ETH";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.fee_kind = pineforge::NativeFeeKind::Percent;
    spec.fee_value = kind == "hold" || kind == "reprice" || kind == "margin" ? 0.0 : 0.04;
    spec.slippage_ticks = kind == "turn" || kind == "bracket" ? 1 : 0;
    if (kind != "hold" && kind != "reprice") {
        spec.report_policy = pineforge::NativeReportPolicy::KernelRecorded;
        spec.report_open_position_at_end = true;
    }
    if (kind == "margin") {
        pineforge::NativeMarginModel margin;
        margin.initial_long = margin.initial_short = 1.0;
        margin.maintenance_long = margin.maintenance_short = 1.0;
        spec.margin = margin;
    }
    if (kind == "ladder") {
        pineforge::NativeRiskLimits risk;
        risk.max_drawdown = pineforge::NativeLossLimit{90.0, /*percent=*/true};
        spec.risk = risk;
    }
    return spec;
}

// A sum over bytes. The fields go in one by one, as the gaps between them hold nothing.
struct Sum {
    std::uint64_t value = 1469598103934665603ull;
    void bytes(const void* at, std::size_t size) {
        const auto* byte = static_cast<const unsigned char*>(at);
        for (std::size_t i = 0; i < size; ++i) value = (value ^ byte[i]) * 1099511628211ull;
    }
    template<class... T> void fields(const T&... one) { (bytes(&one, sizeof one), ...); }
};

// The line about a run. A strategy that trades and closes nothing isn't of its kind, and
// a library counted with it wouldn't know the way of a close.
bool told(const std::string& kind, const pineforge::ReportC& report) {
    Sum sum;
    int closed = 0;
    sum.fields(report.total_trades, report.net_profit, report.script_bars_processed);
    for (int i = 0; i < report.trades_len; ++i) {
        const auto& t = report.trades[i];
        sum.fields(t.entry_time, t.exit_time, t.entry_price, t.exit_price, t.pnl, t.pnl_pct, t.is_long,
                   t.max_runup, t.max_drawdown, t.qty, t.commission, t.entry_bar_index, t.exit_bar_index,
                   t.open_at_end, t.entry_commission);
        closed += !t.open_at_end;
    }
    sum.bytes(&report.metrics, sizeof report.metrics);
    sum.bytes(report.equity_curve, static_cast<std::size_t>(report.equity_curve_len) * sizeof *report.equity_curve);
    std::printf("%s: %d trades, %.2f, report %016llx\n", kind.c_str(), closed, report.net_profit,
                static_cast<unsigned long long>(sum.value));
    return kind == "hold" || kind == "far" || closed > 0;
}

bool ran(const std::string& kind, std::vector<pineforge::Bar>& bars) {
    const int count = static_cast<int>(bars.size());
    pineforge::ReportC report{};
    bool well = false;
    if (kind == "script") {
        void* script = strategy_create("{}");
        run_backtest(script, bars.data(), count, &report);
        well = told(kind, report);
        strategy_free(script);
    } else {
        Usual host(kind);
        const bool ready = host.configure_native(spec_for(kind)).status == pineforge::NativeSetupStatus::Applied;
        if (ready) host.run(bars.data(), count);
        if (ready && host.native_state().kind == pineforge::NativeLifecycleKind::Completed) {
            host.fill_report(&report);
            well = told(kind, report);
        } else {
            std::fprintf(stderr, "%s: %s\n", kind.c_str(), host.last_error().c_str());
        }
    }
    pineforge::BacktestEngine::free_report(&report);
    return well;
}

} // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    auto bars = made(argc > 2 ? std::atoi(argv[2]) : 20000);
    int runs = 0;
    for (const std::string kind : {"hold", "far", "cross", "rest", "turn", "bracket", "ladder", "reprice", "exits", "margin", "script"}) {
        if (!only.empty() && only != kind) continue;
        if (kind == "script" && !strategy_create) continue;
        if (!ran(kind, bars)) return 1;
        ++runs;
    }
    if (!runs) std::fprintf(stderr, "usual_orders [<kind> <bars>]\n");
    return runs ? 0 : 2;
}
