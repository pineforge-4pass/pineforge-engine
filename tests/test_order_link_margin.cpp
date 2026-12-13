// SPDX-License-Identifier: Apache-2.0
// Recorded money programs start at a closing calculation and end at an open.
#include "order_link_replay.hpp"

#include <array>
#include <optional>

namespace {
using namespace order_link_replay;
namespace machine = pineforge::order_machine;

const Table tables[] = {
#include "order_link_margin.inc"
    {"money calculations", order_words::money_example},
    {"money settlements", order_words::money_trade_example},
    {"repeated closes", R"PFTSV(set	test	n	account	cap	orders on close	ids before	lots before	bars	calls	fills	position at each close	margin calls	touches	decides	first extreme	raw bars	equity at each close	trades
twice	close	1	capital=689374.4499999976;long=0.4;short=0.7;slippage=2;fee=order 2.5;step=1;tick=0.01;point=1	4	no	P,D,F,A,Q,B,C,V	-	3831,3836,3820,3824 3823,3833,3821,3831 3831,3835,3830,3832 3832,3832,3821,3822 3822,3824,3817,3822 3822,3826,3809,3810 3810,3813,3807,3809 3810,3811,3797,3802 3801,3803,3796,3800 3800,3803,3796,3802 3802	0.1 0.0=entry:C:sell:6699:mkt | 4.1 4.5=close_all 4.6=order:P:sell:18044:mkt 4.7=close_all 4.8=exit:Y:B:all:buy:stp3837 4.9=entry:A:buy:18025:mkt | 5.1 5.10=exit:Y:B:1349:buy:lim3791 5.11=entry:C:sell:18012:mkt | 9.1 cancel_all C=order:F:buy:18012:mkt	1:0.0:-6699@3821:mkt 5:4.7:+6699@3824:mkt 5:4.9:+36069@3824:mkt 5:4.6:-18044@3820:mkt 6:5.11:-36037@3808:mkt 10:C:+18012@3804:mkt	0,-6699,-6699,-6699,-6699,18025,-18012,-18012,-18012,-18012	0	default percent_of_equity	leave_own	LLHHHLHHH	38.305,38.36,38.205,38.24 38.23,38.33,38.21,38.305 38.31,38.35,38.3,38.32 38.32,38.32,38.21,38.215 38.215,38.24,38.165,38.22 38.22,38.255,38.09,38.1 38.1,38.13,38.07,38.09 38.095,38.11,37.97,38.02 38.01,38.03,37.96,38 38,38.03,37.96,38.02 38.02,38.02,37.78,37.86	689374.4499999976,688702.0499999976,688635.0599999976,689304.9599999976,689304.9599999976,685918.2199999976,685375.0999999975,686635.9399999975	6699@3821>3824:265.46/-940.36 18044@3824>3820:0/-723.0107 18025@3824>3808:359.25067/-2885.2493 18012@3808>3804:2160.1904/-901.84955
twice	close	2	capital=384766.409999999;long=0.4;short=0.7;slippage=2;fee=order 2.5;step=1;tick=0.01;point=1	4	no	P,D,F,A,Q,B,C,V,close_line4	-	4217,4218,4213,4213 4213,4218,4210,4214 4215,4217,4208,4210 4210,4213,4204,4209 4209,4215,4204,4208 4208,4217,4196,4200 4254,4332,4250,4288 4289,4298,4266,4272 4272,4314,4267,4304 4303,4317,4299,4314 4314	0.1 0.0=entry:C:buy:9128:mkt | 1.1 1.1=entry:B:buy:22787:mkt | 3.1 3.3=exit:V:*:half:sell:lim4419+stp3999 3.4=exit:V:*:half:sell:lim4222 | 4.1 4.5=close_all 4.6=entry:B:buy:13683:mkt 4.7=close_all 4.8=exit:X:A:all:buy:lim4204+stp4212 4.9=entry:C:buy:6843:mkt | 5.1 5.10=exit:V:*:half:sell:lim4410 | 9.1 cancel_all Z=order:F:buy:1:mkt	1:0.0:+9128@4215:mkt 5:4.6:+13683@4210:mkt 5:4.9:+6843@4210:mkt 5:4.7:-9128@4206:mkt 5:Margin:-20526@4206:mkt 10:Z:+1@4316:mkt	0,9128,9128,9128,9128,0,0,0,0,0	1	cost refused, default percent_of_equity, exit asleep, margin open	look_off call_once	LHHLHLHLL	42.17,42.18,42.13,42.13 42.13,42.18,42.1,42.14 42.15,42.17,42.08,42.1 42.1,42.13,42.04,42.09 42.09,42.145,42.04,42.08 42.08,42.17,41.955,42 42.54,43.32,42.5,42.88 42.885,42.98,42.66,42.72 42.72,43.14,42.67,43.04 43.03,43.17,42.99,43.14 43.14,43.5,43.13,43.42	384766.4099999990,384672.6299999990,384307.5099999990,384216.2299999991,384124.9499999990,383111.3499999987,383111.3499999987,383111.3499999987	9128@4215>4206:271.34/-1006.58 13683@4210>4206:0/-549.82 6843@4210>4206:0/-276.22
twice	close	3	capital=781039.5242319996;long=1;short=1;slippage=0;fee=percent 0;step=0.0001;tick=0.01;point=1	3	no	F,B,P,C,Q,D,A,close_all	-	161617,162076,161591,162029 162029,162061,161462,161565 161565,161606,161000,161152 161152,161496,161141,161277 161278,161375,160780,160867 160868,161824,160796,161630 161630,161959,161511,161601 161600,162129,161553,161970 161970,162245,161689,161819 161818,162677,161616,162400 162401	0.1 0.0=order:P:buy:67.4851:mkt | 1.1 1.1=order:P:buy:483.7106:mkt | 3.1 3.3=exit:Y:A:all:buy:lim161116+stp161438 3.4=exit:V:*:half:sell:lim161922+stp160632 | 4.1 4.5=entry:B:buy:417.5464:mkt 4.6=entry:C:buy:77.605:mkt 4.7=close_all 4.8=exit:V:*:all:sell:lim161832+stp159902 4.9=close_all | 5.1 5.10=entry:A:sell:483.1078:mkt | 6.1 6.12=order:Q:sell:57.9916:lim162409 6.13=entry:C:buy:483.264:mkt | 9.1 cancel_all Z=order:F:buy:0.0001:mkt	1:0.0:+67.4851@162029:mkt 5:4.6:+77.605@160868:mkt 5:4.9:-67.4851@160868:mkt 6:5.10:-560.7128@161630:mkt 6:Margin:+7.8504@161959:mkt 7:6.13:+475.2574@161600:mkt 10:Z:+0.0001@162401:mkt	0,67.4851,67.4851,67.4851,67.4851,77.605,-475.2574,0,0,0	1	closing part only, cost refused, exit asleep, margin extreme	cost_off leave_own call_once	hhlhlllhl	-	781039.5242319996,780726.3933679997,780447.6799049997,780532.0362799997,780255.3473699996,780847.3723209995,780959.3691509991,780964.1217249990	67.4851@162029>160868:21.595232/-842.8889 77.605@160868>161630:741.9038/-55.8756 7.8504@161630>161959:9.341976/-25.827816 475.2574@161630>161600:565.55634/-1563.5968
)PFTSV"},
};

constexpr int closes = 10;
constexpr std::array<int, 8> equity_bars{0, 1, 2, 3, 4, 5, 6, 9};

struct Holding {
    std::string id;
    machine::Steps steps;
    double price;
};

struct MoneyProgram : Program {
    Words seen;
    std::vector<Holding> held;
    std::optional<double> last_open;
    order_words::MoneySettings money;
    std::map<order_words::Moment, Calls> schedule;
    order_words::UnitScale scale{quantity_step};

    void account(const std::string& text) {
        std::map<std::string, std::string> settings;
        for (const auto& item : split(text, ';')) {
            const auto parts = split(item, '=');
            if (parts.size() != 2) invalid("one value per account field", item);
            if (parts[1].empty()) recording_fault("the recorded account field has no value", item);
            if (!settings.emplace(parts[0], parts[1]).second)
                recording_fault("the recording repeats an account field", item);
        }
        const auto get = [&](const std::string& key) -> const std::string& {
            const auto found = settings.find(key);
            if (found == settings.end()) recording_fault("the account lacks " + key, text);
            return found->second;
        };
        config.initial_capital = signed_number(get("capital"));
        config.margin_long = 100 * number<double>(get("long"));
        config.margin_short = 100 * number<double>(get("short"));
        config.slippage = number<int>(get("slippage"));
        quantity_step = number<double>(get("step"));
        price_tick = number<double>(get("tick"));
        point_value = number<double>(get("point"));
        if (!quantity_step || !price_tick || !point_value)
            recording_fault("the recorded step, tick or point value is zero", text);
        scale = order_words::UnitScale(quantity_step);
        const auto fee = words(get("fee"));
        if (fee.size() != 2) invalid("commission kind and amount", get("fee"));
        using pineforge::CommissionType;
        CommissionType type;
        if (fee[0] == "percent") type = CommissionType::PERCENT;
        else if (fee[0] == "unit") type = CommissionType::CASH_PER_CONTRACT;
        else if (fee[0] == "order") type = CommissionType::CASH_PER_ORDER;
        else throw NotPlayed("unknown commission kind: " + fee[0]);
        config.commission_type = static_cast<int>(type);
        config.commission_value = number<double>(fee[1]);
        if (settings.size() != 8) invalid("eight account fields", text);
    }

    std::string trade_units(double quantity) const {
        // Keep a nonfinite result visible to the comparison. Rounding it
        // to a whole step could turn it into an ordinary position.
        if (!std::isfinite(quantity)) return value(quantity);
        return scale.units(std::llround(std::abs(quantity) / quantity_step));
    }

    void before(const std::string& ids, const std::string& lots) {
        if (ids != "-") {
            for (const auto& id : split(ids, ',')) {
                if (id.empty()) recording_fault("the recording has an empty earlier id", ids);
                seen.push_back(lot_id(id));
            }
        }
        if (lots == "-") return;
        for (const auto& lot : split(lots, ',')) {
            const auto pair = split(lot, ':');
            if (pair.size() != 2 || pair[0].empty()) invalid("id:signed units@tick", lot);
            const auto trade = split(pair[1], '@');
            if (trade.size() != 2 || trade[0].find_first_of("+-") != 0)
                invalid("signed units@tick", lot);
            const double units = signed_number(trade[0]);
            if (!pineforge::order_action::on_quantity_grid(units, quantity_step))
                invalid("nonzero holding on the quantity step", lot);
            const auto steps = std::llround(units / quantity_step);
            if (!held.empty() && (steps > 0) != (held.front().steps > 0))
                recording_fault("the recording carries lots on both sides", lots);
            const auto id = lot_id(pair[0]);
            if (std::find(seen.begin(), seen.end(), id) == seen.end()) seen.push_back(id);
            held.push_back({id, steps, number<double>(trade[1]) * price_tick});
        }
    }

    void calls(const std::string& text) {
        Reader reader{};
        const auto prices = [&](Call& call, const std::string& spec) {
            const order_words::Levels levels(spec, price_tick, call.kind == Kind::Exit);
            call.limit = levels.limit;
            call.stop = levels.stop;
            call.profit = levels.profit;
            call.loss = levels.loss;
            call.trail_price = levels.trail_price;
            call.trail_points = levels.trail_points;
            call.offset = levels.offset;
        };
        order_words::read_calls(text, closes, money.expected.calculations,
            [&](order_words::Moment at, const std::string& name, const std::string& word) {
                schedule[at].push_back(reader.parse(word, name, prices, true));
            });
        last_line = reader.last_line;
    }

    // The link chooses the nearer extreme using the chart quotes, but
    // trades on ticks. The first-extreme column already includes the
    // raw chart's decision. If the printed ticks give the opposite path,
    // move only within their rounding cells, keeping all four ticks.
    void first_extreme(Bar& b, char first) const {
        const bool low = first == 'L' || first == 'l';
        const auto low_first = [&] { return b.open - b.low <= b.high - b.open; };
        if (low_first() == low || b.high == b.low) return;
        // Even if the close pins one extreme, three shifts must be
        // enough to reverse a one-tick difference in the two distances.
        const double shift = (low ? -0.4 : 0.4) * price_tick;
        const auto original = b;
        b.open += shift;
        b.high = std::max({b.high - shift, b.open, b.close});
        b.low = std::min({b.low - shift, b.open, b.close});
        const auto tick_at = [&](double q) { return std::floor(q / price_tick + 0.5); };
        if (low_first() != low || tick_at(b.open) != tick_at(original.open) ||
            tick_at(b.high) != tick_at(original.high) || tick_at(b.low) != tick_at(original.low))
            throw NotPlayed("expected first extreme " + std::string(1, first) +
                            " on the recorded ticks, got " + (low_first() ? "L" : "H"));
    }

    explicit MoneyProgram(const Words& row) {
        account(row[3]);
        config.pyramiding = number<int>(row[4]);
        if (row[5] != "yes" && row[5] != "no") invalid("yes or no", row[5]);
        config.process_orders_on_close = row[5] == "yes";
        if (row.size() >= 22) money.read(row, closes);
        config.close_entries_rule_any = money.any;
        config.calc_on_order_fills = money.after_fills;
        config.backtest_fill_limits_assumption = money.through;
        before(row[6], row[7]);
        calls(row[9]);
        const auto chart = words(row[8]);
        if (chart.size() < closes) recording_fault("the chart lacks recorded bars", row[8]);
        if (chart.size() != closes + 1) invalid("ten bars and the next open", row[8]);
        if (row[15].size() < closes - 1)
            recording_fault("the recording lacks a first extreme after the first bar", row[15]);
        if (row[15].size() != closes - 1 || row[15].find_first_not_of("LlHh") != std::string::npos)
            invalid("first extreme for each bar after the first", row[15]);
        for (int i = 0; i < closes; ++i) {
            const auto fields = split(chart[i], ',');
            if (fields.size() != 4) invalid("open,high,low,close", chart[i]);
            const auto quote = [&](int j) { return number<std::int64_t>(fields[j]) * price_tick; };
            bars.push_back({quote(0), quote(1), quote(2), quote(3), 1,
                            1'735'689'600'000LL + i * interval});
            if (i) first_extreme(bars.back(), row[15][i - 1]);
        }
        if (chart.back() != "?") last_open = number<std::int64_t>(chart.back()) * price_tick;
    }
};

class MoneyPlayer final : public FillPlayer {
    const MoneyProgram& p_;
    std::array<std::size_t, closes> ordinal_{};
    std::vector<Fill> closing_fills_;

    // At the first calculation the close is already the current price.
    // Restore prior ids without trades, and carry the lots into all three
    // books at their booked prices. No new order, admission or entry fee.
    void restore_holdings(const Bar& bar) {
        auto& active = source::OrderLinkTest::active(link_);
        auto orders = active.machine.state();
        auto money = active.account.state();
        orders.seen = p_.seen;
        for (const auto& lot : p_.held) {
            const auto ticket = ++orders.tail;
            const auto opening = ++active.last_opening;
            const auto size = std::abs(lot.steps);
            const double units = lot.steps * p_.quantity_step;
            const pineforge::execution::Fill fill{lot.price, lot.id, {}, opening, 0.0};
            const auto result = settle_native_execution_at(
                pineforge::order_action::Transact{units}, fill,
                {bar.timestamp, 0, std::nullopt, active.rate});
            if (result.status != pineforge::execution::Status::Applied ||
                result.opened_lot_incarnation != opening || result.closed_units != 0)
                throw NotPlayed("expected carried lot " + lot.id + " " + value(units) +
                                ", got " + value(result.opened_units) + " opened");
            orders.lots.push_back({ticket, lot.id, 0, lot.steps, size, lot.price, {}, {}});
            money.lots.push_back({ticket, lot.steps, lot.price, 0});
            active.held[ticket] = {opening, size, active.entry_lots.size()};
            active.entry_lots.push_back(ticket);
            active.openings[ticket] = opening;
        }
        active.machine.restore(std::move(orders));
        active.account.restore(std::move(money));
        active.machine.start();
        const auto actual = native_open_lots(bar.close);
        if (actual.size() != p_.held.size())
            throw NotPlayed("expected " + std::to_string(p_.held.size()) + " carried lots, got " +
                            std::to_string(actual.size()));
        for (std::size_t i = 0; i < actual.size(); ++i) {
            const auto& a = actual[i];
            const auto& lot = p_.held[i];
            const auto units = lot.steps * p_.quantity_step;
            if (a.entry_label != lot.id || a.entry_price != lot.price ||
                a.signed_units != units || a.entry_commission != 0)
                throw NotPlayed("expected " + lot.id + ":" + value(units) + "@" +
                                value(lot.price) + " fee 0, got " + a.entry_label + ":" +
                                value(a.signed_units) + "@" + value(a.entry_price) +
                                " fee " + value(a.entry_commission));
        }
    }

    void calculation(std::size_t index, const Bar& bar) override {
        if (!index) restore_holdings(bar);
        FillPlayer::calculation(index, bar);
        const auto& run = source::OrderLinkTest::active(link_);
        const double units = signed_position_size();
        const double balance = current_equity() + open_profit(run.here);
        const auto k = ++ordinal_.at(index);
        if (p_.money.has_readings()) {
            const auto quantity = (units < 0 ? "-" : "") + p_.trade_units(units);
            readings.record({index, k}, quantity, balance, run.closing);
            if (run.closing && index + 1 == p_.bars.size()) closing_fills_ = fills();
        }
        if (run.closing) {
            position.at(index) = units;
            equity.at(index) = balance;
        }
    }

    const Calls& commands(std::size_t index) const override {
        static const Calls empty;
        const auto it = p_.schedule.find({index, ordinal_.at(index)});
        return it == p_.schedule.end() ? empty : it->second;
    }

public:
    explicit MoneyPlayer(const MoneyProgram& p) : FillPlayer(p), p_(p) {
        ordinal_.front() = p.money.first - 1;
    }
    std::array<double, closes> position{}, equity{};
    order_words::MoneyReadings readings;

    std::vector<Fill> recorded_fills() const {
        return p_.money.has_readings() ? closing_fills_ : fills();
    }

    void play() {
        Player::play();
        if (!p_.last_open) return;
        // Only the next open was recorded. Even a flat extra bar would
        // deliver more looks and could trade a second margin call.
        auto& active = source::OrderLinkTest::active(link_);
        active.bar.index = closes;
        active.bar.time_ms = p_.bars.back().timestamp + interval;
        link_.open(*p_.last_open, [](const source::OrderLink::Piece&, bool) {});
        link_.end();
    }
};

template<std::size_t N>
std::array<double, N> readings(const std::string& text, const std::string& field) {
    const auto cells = split(text, ',');
    if (cells.size() < N) recording_fault("the recording lacks " + field + " readings", text);
    if (cells.size() != N) invalid(std::to_string(N) + " " + field + " readings", text);
    std::array<double, N> result{};
    std::transform(cells.begin(), cells.end(), result.begin(), signed_number);
    return result;
}

struct RecordedTrade {
    std::string text;
    double units;
    machine::Steps entry, exit;
    std::optional<std::pair<double, double>> excursions;
};

RecordedTrade read_trade(const std::string& text) {
    const auto parts = split(text, ':');
    const auto trade = split(parts.front(), '@');
    const auto prices = split(trade.back(), '>');
    const auto figures = split(parts.back(), '/');
    if (parts.size() != 2 || trade.size() != 2 || prices.size() != 2 || figures.size() != 2)
        invalid("units@entry>exit:run-up/drawdown", text);
    RecordedTrade result{text, number<double>(trade[0]), number<machine::Steps>(prices[0]),
                         number<machine::Steps>(prices[1]), std::nullopt};
    if (parts[1] != "?/?")
        result.excursions.emplace(number<double>(figures[0]), signed_number(figures[1]));
    return result;
}

Difference trade_difference(const MoneyProgram& p, const MoneyPlayer& host,
                            const std::vector<RecordedTrade>& trades) {
    const auto count = host.closed_trade_count();
    if (trades.size() != count)
        return {"closed trades", std::to_string(trades.size()), std::to_string(count)};
    const auto equal = [](double expected, double actual) {
        return std::abs(expected - actual) <= std::max(0.6e-6, 1.2e-7 * std::abs(expected));
    };
    for (std::size_t i = 0; i < count; ++i) {
        const auto& want = trades[i];
        const auto got = host.closed_trade(i);
        const auto size = p.trade_units(got.qty);
        const auto entry = std::round(got.entry_price / p.price_tick);
        const auto exit = std::round(got.exit_price / p.price_tick);
        // The host stores drawdown as a magnitude; the recording signs it.
        const auto drawdown = -got.max_drawdown;
        if (order_words::same_units(want.units, size) && want.entry == entry && want.exit == exit &&
            (!want.excursions || (equal(want.excursions->first, got.max_runup) &&
                                  equal(want.excursions->second, drawdown)))) continue;
        return {"trade[" + std::to_string(i) + "]", want.text,
                size + "@" + value(entry) + ">" + value(exit) + ":" +
                value(got.max_runup) + "/" + value(drawdown)};
    }
    return {};
}

struct Recording {
    std::vector<Fill> fills;
    std::array<double, closes> position;
    std::optional<std::array<double, equity_bars.size()>> equity;
    std::optional<std::vector<RecordedTrade>> trades;
};

Difference compare(const MoneyProgram& p, MoneyPlayer& host, const Recording& expected) {
    auto diff = first_fill(expected.fills, host.recorded_fills());
    if (!diff.column.empty()) return diff;
    const auto& readings = p.money.expected;
    if (readings.calculations != host.readings.calculations)
        return {"calculations", order_words::join(readings.calculations),
                order_words::join(host.readings.calculations)};
    if (!readings.equity.empty() && readings.equity != host.readings.equity)
        return {"equity at close", order_words::join(readings.equity, ","),
                order_words::join(host.readings.equity, ",")};
    for (int bar = 0; bar < closes; ++bar) {
        const auto want = expected.position[bar], got = host.position[bar];
        if (!(std::abs(want - got) < 1e-9))
            return {"position at close[" + std::to_string(bar) + "]", value(want), value(got)};
    }
    for (std::size_t i = 0; expected.equity && i < equity_bars.size(); ++i) {
        const auto bar = equity_bars[i];
        const auto want = (*expected.equity)[i], got = host.equity[bar];
        // The recording prints ten decimal places. Allow for the last
        // bits of summing the lots and their charges in account currency.
        if (!(std::abs(want - got) < 1e-7)) {
            std::ostringstream recorded, played;
            recorded << std::setprecision(17) << want;
            played << std::setprecision(17) << got;
            return {"equity at close[" + std::to_string(bar) + "]", recorded.str(), played.str()};
        }
    }
    if (!expected.trades) return {};
    return trade_difference(p, host, *expected.trades);
}

struct Money {
    using Host = MoneyPlayer;
    static constexpr bool has_close_rule = false;
    static constexpr Header header{order_words::money_header, "trades", nullptr, order_words::money_columns};

    static MoneyProgram program(const Words& row) { return MoneyProgram(row); }
    static Recording recording(const MoneyProgram& p, const Words& row) {
        const auto bars = closes + (p.last_open && !p.money.has_readings());
        auto fills = read_fills(row[10], bars);
        const auto calls = std::count_if(fills.begin(), fills.end(),
                                         [](const Fill& f) { return f.name == "Margin"; });
        if (row[12] != "-" && calls != number<int>(row[12]))
            recording_fault("the recorded fills show " + std::to_string(calls) + " margin calls", row[12]);
        Recording result{std::move(fills), readings<closes>(row[11], "position"), {}, {}};
        if (!p.money.has_readings() && row[17] != "-")
            result.equity = readings<equity_bars.size()>(row[17], "equity");
        if (row.size() == 19 || row.size() == 23) {
            result.trades.emplace();
            for (const auto& trade : words(row.back())) result.trades->push_back(read_trade(trade));
        }
        return result;
    }
};

// R sells the carried F lot at the next open. Check that the run finishes
// independently of the comparison with the recorded fills and balances.
bool carried_lot_closes_at_open() {
    const std::string label = "bmc1 blind n=2";
    std::istringstream input(tables[0].text);
    std::string line;
    while (read_line(input, line)) {
        const auto row = split(line, '\t');
        if (row.size() < 3 || identity(row) != label) continue;
        try {
            if (row.size() < split(Money::header.required, '\t').size())
                recording_fault("the recorded money program lacks columns", line);
            const MoneyProgram program(row);
            try {
                MoneyPlayer host(program);
                host.play();
                if (host.last_run_status() == 0 && host.last_error().empty()) return true;
                std::cout << "FAIL " << label << ": expected status 0, error ''; got "
                          << host.last_run_status() << ", '" << host.last_error() << "'\n";
            } catch (const std::exception& error) {
                std::cout << "FAIL " << label << ": expected a completed replay, got " << error.what() << '\n';
            }
        } catch (const order_words::InvalidRecording& error) {
            std::cout << "NOT COMPARED " << label << " not played: " << error.what() << '\n';
        } catch (const std::exception& error) {
            std::cout << "FAIL " << label << ": " << error.what() << '\n';
        }
        return false;
    }
    std::cout << "NOT COMPARED expected " << label << ", got no matching row\n";
    return false;
}

// The first embedded program sells at the high and buys back at the
// last open. With no fees, its best gain is the fall to the lowest low.
bool money_readings() {
    std::istringstream sample(tables[0].text);
    std::string header, row;
    read_line(sample, header);
    read_line(sample, row);
    const auto fields = split(row, '\t');
    const auto fills = read_fills(fields.at(10), closes + 1);
    const auto& sale = fills.at(0);
    const auto& cover = fills.at(1);
    const MoneyProgram p(fields);
    const auto low = std::min_element(p.bars.begin() + sale.bar, p.bars.end(),
                                      [](const Bar& a, const Bar& b) { return a.low < b.low; });
    const auto gain = -sale.units * (sale.ticks * p.price_tick - low->low);
    const auto trade = value(-sale.units) + "@" + value(sale.ticks) + ">" + value(cover.ticks)
                     + ":" + value(gain) + "/0";
    std::istringstream with_trades(header + "\ttrades\n" + row + "\t" + trade + "\n");
    std::istringstream without_equity(header + "\n" + row.substr(0, row.rfind('\t')) + "\t-\n");
    const bool trades = table<Money>(with_trades, "closed trades", true);
    const bool positions = table<Money>(without_equity, "fills and positions", true);
    return trades && positions;
}
} // namespace

int main() {
    const bool carried = carried_lot_closes_at_open();
    const bool readings = money_readings();
    const bool outcomes = order_words::check_money_outcomes([](std::istream& input, const std::string& name) {
        return table<Money>(input, name, true);
    });
    const bool external = order_words::check_money_outcomes([](std::istream& input, const std::string& name) {
        return table<Money>(input, name, false);
    }, true);
    const int result = order_link_replay::replay<Money>(tables, "PINEFORGE_ORDER_PROGRAMS_MARGIN");
    return carried && readings && outcomes && external ? result : 1;
}
