// A named close buys the short the script saw, even if a margin call
// buys back some of those units before the close fills.
// Not measured on TradingView: the sizes and prices here guard the named close's
// remaining short and the long it opens on these invented bars.
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr int close_bar = 2;
constexpr char comment[] = "Cover short";

Bar bar(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, (index + 1) * std::int64_t{86'400'000}};
}

class ShortBook final : public source::PineStrategyHost {
public:
    ShortBook() {
        attach_pine_execution_adapter();
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        source::PineStrategyConfig config;
        config.initial_capital = 2295;
        config.pyramiding = 2;
        config.margin_short = 100;
        config.slippage = 2;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0 || index == 1) {
            constexpr double market = std::numeric_limits<double>::quiet_NaN();
            strategy_entry("short", false, market, market, index == 0 ? 5 : 35);
        }
        if (index == close_bar) {
            at_placement = signed_position_size();
            exits_at_placement = trade_count();
            strategy_close("short", comment);
        }
        if (index == close_bar + 1) after_close = signed_position_size();
    }

    double at_placement = 0.0;
    int exits_at_placement = -1;
    double after_close = std::numeric_limits<double>::quiet_NaN();
};
} // namespace

int main() {
    const Bar bars[]{bar(0, 52, 52, 52, 52), bar(1, 52, 52, 52, 52),
                     bar(2, 52, 55, 51, 53), bar(3, 53, 53, 53, 53)};
    ShortBook book;
    book.run(bars, 4);

    int calls = 0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade t = book.get_trade(i);
        if (!t.is_long && t.exit_bar_index == close_bar && t.exit_comment == "Margin call")
            ++calls;
    }
    if (!book.last_error().empty() || calls != 2 || book.trade_count() != 3) {
        std::printf("NOT COMPARED: expected two short margin calls on bar %d and a script exit; "
                    "got %d calls, %d trades, error '%s'\n",
                    close_bar, calls, book.trade_count(), book.last_error().c_str());
        return 1;
    }
    const Trade first = book.get_trade(0), second = book.get_trade(1), cover = book.get_trade(2);
    if (book.exits_at_placement != 1 || first.exit_comment != "Margin call"
        || first.qty != 4 || first.exit_price != 57
        || second.exit_comment != "Margin call" || second.qty != 1 || second.exit_price != 55
        || book.at_placement != -36) {
        std::printf("NOT COMPARED: expected 4 at 57, then 1 at 55, with one exit and -36 "
                    "at placement; got '%s' %.17g at %.17g, '%s' %.17g at %.17g, "
                    "%d exits and position %.17g\n",
                    first.exit_comment.c_str(), first.qty, first.exit_price,
                    second.exit_comment.c_str(), second.qty, second.exit_price,
                    book.exits_at_placement, book.at_placement);
        return 1;
    }
    if (book.after_close != second.qty) {
        std::printf("FAIL: expected a long of %.17g after the close; got %.17g\n",
                    second.qty, book.after_close);
        return 1;
    }
    if (book.report_trade_count() != 4) {
        std::printf("NOT COMPARED: expected four trades including the open long; got %d\n",
                    book.report_trade_count());
        return 1;
    }
    const Trade opened = book.get_report_trade(3);
    if (cover.is_long || cover.exit_bar_index != close_bar || cover.exit_comment != comment
        || cover.exit_price != second.exit_price || !opened.is_long || !opened.open_at_end
        || opened.entry_bar_index != close_bar || opened.entry_comment != comment
        || opened.entry_price != cover.exit_price || opened.qty != book.after_close
        || cover.qty + opened.qty != -book.at_placement) {
        std::printf("FAIL: expected the close to cover 35 and open 1 long at 55, both '%s'; "
                    "got %.17g at %.17g '%s' and %.17g at %.17g '%s'\n", comment,
                    cover.qty, cover.exit_price, cover.exit_comment.c_str(),
                    opened.qty, opened.entry_price, opened.entry_comment.c_str());
        return 1;
    }
    return 0;
}
