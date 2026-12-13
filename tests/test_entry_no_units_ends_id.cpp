// Recorded on TradingView (rule 5 of the order machine): a strategy.entry
// or strategy.order call with no units ends the waiting order of its id
// and sends nothing in its place.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <variant>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

constexpr double market = std::numeric_limits<double>::quiet_NaN();
constexpr double start = 100;
enum class Method { Entry, Order };
enum class Call { None, Market, Stop, FlatMarket, ZeroMarket };

class Book final : public source::PineStrategyHost {
public:
    Book(bool buy, bool stop, Method method, Call call)
        : buy_(buy), stop_(stop), method_(method), call_(call),
          level_(start + (buy == stop ? 10 : -10)), next_stop_(start + (buy ? 5 : -5)) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.pyramiding = 3;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            send_a(10, stop_ ? market : level_, stop_ ? level_ : market);
            if (call_ != Call::FlatMarket) strategy_entry("B", buy_, market, market, 1);
        }
        if (bar == 1) {
            held_ = live_position_size();
            waiting_ = pending_order_count();
            if (call_ != Call::None)
                send_a(call_ == Call::ZeroMarket ? 0 : 0.5, market,
                       call_ == Call::Stop ? next_stop_ : market);
            left_ = pending_order_count();
        }
    }

    bool check(const char* name) {
        // After the call, give a market order, the new stop and the older
        // order a chance to fill at separate opens, in that order.
        const double opens[] = {start, start, start, next_stop_, level_};
        Bar bars[5]{};
        for (int i = 0; i < 5; ++i) {
            const double p = opens[i];
            bars[i] = Bar{p, p, p, p, 1, (i + 1) * 60'000LL};
        }
        run(bars, 5, "1", "1");
        const std::string row = std::string(buy_ ? "long " : "short ")
            + (stop_ ? "old stop " : "old limit ")
            + (method_ == Method::Entry ? "strategy.entry " : "strategy.order ") + name;
        const double sign = buy_ ? 1 : -1;
        const double held = call_ == Call::FlatMarket ? 0 : sign;
        const auto events = native_events(0);
        if (last_run_status() || !last_error().empty() || script_bars_processed() != 5
            || events.empty() || held_ != held || waiting_ != 1) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/5 "
                         "events %zu/>0 held %g/%g waiting %d/1\n", row.c_str(), last_run_status(),
                         last_error().c_str(), static_cast<long long>(script_bars_processed()),
                         events.size(), held_, held, waiting_);
            return false;
        }
        // Even a request rejected by the native book would mean the
        // adapter sent something. Only the original A should be submitted.
        int submitted = 0, fills = 0;
        double price = market;
        for (const auto& event : events) {
            if (!event.command) continue;
            const auto& cmd = *event.command;
            if (const auto* accepted = std::get_if<no::AcceptedEvent>(&cmd)) {
                if (accepted->request().label == "A") ++submitted;
            } else if (const auto* rejected = std::get_if<no::RejectedEvent>(&cmd)) {
                if (rejected->request.label == "A") ++submitted;
            } else if (const auto* replaced = std::get_if<no::ReplacedEvent>(&cmd)) {
                if (replaced->successor_request().label == "A") ++submitted;
            } else if (const auto* refused = std::get_if<no::ReplaceRejectedEvent>(&cmd)) {
                if (refused->attempted.label == "A") ++submitted;
            } else if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&cmd)) {
                if (fill->request().label == "A") {
                    ++fills;
                    price = fill->resolved_price;
                }
            }
        }
        const int control = call_ == Call::None;
        const double final = held + sign * 10 * control;
        if (submitted == 1 && left_ == control && fills == control
            && (!control || price == level_) && live_position_size() == final)
            return true;
        std::fprintf(stderr, "%s FAIL: submitted %d/1 waiting after call %d/%d "
                     "A fills %d/%d price %g/%g final %g/%g\n", row.c_str(), submitted,
                     left_, control, fills, control, price, control ? level_ : market,
                     live_position_size(), final);
        return false;
    }

private:
    void send_a(double qty, double limit, double stop) {
        if (method_ == Method::Entry)
            strategy_entry("A", buy_, limit, stop, qty);
        else
            strategy_order("A", buy_, qty, limit, stop);
    }

    bool buy_, stop_;
    Method method_;
    Call call_;
    double level_, next_stop_;
    double held_ = market;
    int waiting_ = -1, left_ = -1;
};
} // namespace

int main() {
    bool ok = true;
    for (bool buy : {false, true}) {
        for (bool stop : {false, true}) {
            ok &= Book(buy, stop, Method::Entry, Call::None).check("(1) no new call");
            ok &= Book(buy, stop, Method::Entry, Call::Market).check("(2) market while held");
            ok &= Book(buy, stop, Method::Entry, Call::Stop).check("(3) stop while held");
            ok &= Book(buy, stop, Method::Entry, Call::FlatMarket).check("(4) market from flat");

            ok &= Book(buy, stop, Method::Order, Call::None).check("control: no new call");
            ok &= Book(buy, stop, Method::Order, Call::ZeroMarket).check("(a) zero while held");
            ok &= Book(buy, stop, Method::Order, Call::Market).check("(b) half step while held");
            ok &= Book(buy, stop, Method::Order, Call::FlatMarket).check("(c) half step from flat");
        }
    }
    return ok ? 0 : 1;
}
