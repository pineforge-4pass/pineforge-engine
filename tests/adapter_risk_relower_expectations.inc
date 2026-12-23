// Harvested from the Pine adapter as it stood on main
// 683a82f ("Docs: the subscription pump's chronology against the script
// interval (R5 lane L6d, item 3)"), the base of audit lane N12, BEFORE this
// lane: no part of TradingView's strategy.risk.* moved onto the kernel's
// generic risk limits (none can — see docs/design/native-feature-parity.md
// §3.6), so the adapter after the lane reproduces every `adapter` literal bit
// for bit and the `kernel` literals are the kernel's own outcome on the same
// tape, pinned so the measured divergence cannot drift silently.
//
// Provenance: this same translation unit was compiled against that tree's
// build-on/lib/libpineforge.a (snapshot /tmp/n12-base-lib, corpus 442d497b)
// with the project's own test flags
//   c++ -O3 -DNDEBUG -std=c++17 -arch arm64 -ffp-contract=off -UNDEBUG
// and run with PF_DUMP=1; the rows below are that run's output transcribed
// verbatim, to seventeen significant digits. Re-harvest with PF_DUMP=1 on
// this binary if a scenario is ever added.
//
// Re-harvested the same way for lane W10-DIAG-UNKNOWN rule CAP-ON: MG13 and
// MG14's adapter literals only. Their scripts' own
// set_pine_risk_max_intraday_filled_orders statement now counts as
// TradingView does, which under process_orders_on_close takes the cap's
// close for a same-bar MARKET fill at the next open
// (tests/fixtures/intraday_cap_tv), where the base booked it at the fill
// bar's high or close. The kernel literals and every other row are unchanged.
//
// Row spelling: side units @entry_hour:entry_price->exit_hour:exit_price
// pnl exit_id exit_comment close_cause, then the final signed book. Hours
// count from the start of the tape. The adapter stamps a fill with the bar it
// filled on. The kernel stamps it with the fill's own time: a close on bar h
// has hour h + 1.
// expectation corrected: the kernel's hours h -> h + 1, for that reason.

namespace {

// No units close before the final mark; the same-side opening is admitted.
// Tape d1 SHA-256: 5beeac719db4c7b6d84c31bf94f8bd9ac80cecaac8483e9900ec0b9532f36fd5
// Tape d4b SHA-256: 0acb1158cea715b0e6cb5c6a838d997c6baf358c79df2433ad21a12fece399ac
const Expected kDrawdownCadence{
    "MG10-a",
    "L 100 @0:100->3:99 pnl=-100 id='' c='' cause=6 | L 100 @2:99->3:99 pnl=0 id='' c='' cause=6 | pos=200",
    "pos=100"};

// expectation corrected: two reversals and an open long -> one reversal
// followed by its drawdown close, because TradingView tests closing fills.
// The long loses 100 * (94 - 100) = -600; the short closes at its own 94
// entry for zero. The turn shows its order id and drawdown shows its reason.
// Tape d4a SHA-256: 8a5bd165a195e74ecf72ce6336a369b7892828acef6ee5dccf662be38440dc4a
const Expected kDrawdownReversal{
    "MG10-b",
    "L 100 @0:100->2:94 pnl=-600 id='S' c='S' cause=1 | S 100 @2:94->3:94 pnl=0 id='Close Position (Max Drawdown)' c='Close Position (Max Drawdown)' cause=4 | pos=0",
    "pos=100"};

// expectation corrected: 5 rows (day 4 refused) -> 6 rows (day 4 admitted),
// because max_cons_loss_days counts each chart day's net realized result at
// day rollover (#1178): day 2 nets +100 (resets streak to 0), day 3 nets
// -200 (streak 1 < 2), so day 4's entry fills @72:100 and closes @73:101
// for +100, matching the kernel's 6 rows.
const Expected kLossDaysOrdered{
    "MG11-a",
    // Entry closes name their target in the id and the default comment.
    "L 100 @0:100->1:99 pnl=-100 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | L 100 @24:100->25:102 pnl=200 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | L 100 @26:100->27:99 pnl=-100 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | L 100 @48:100->49:99 pnl=-100 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | L 100 @50:100->51:99 pnl=-100 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | L 100 @72:100->73:101 pnl=100 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | pos=0",
    "L 100 @1:100->2:99 pnl=-100 id='X' c='' cause=1 | L 100 @25:100->26:102 pnl=200 id='X' c='' cause=1 | L 100 @27:100->28:99 pnl=-100 id='X' c='' cause=1 | L 100 @49:100->50:99 pnl=-100 id='X' c='' cause=1 | L 100 @51:100->52:99 pnl=-100 id='X' c='' cause=1 | L 100 @73:100->74:101 pnl=100 id='X' c='' cause=1 | pos=0"};

// expectation corrected: 5 rows (day 3 admitted) -> 4 rows (day 3 refused),
// because max_cons_loss_days counts each chart day's net realized result at
// day rollover (#1178): day 1 nets -50 (streak 1), day 2 nets -50 (streak 2,
// halted at day 3's open), so day 3's entry @48 is refused, matching the
// kernel's 4 rows.
const Expected kLossDaysNetted{
    "MG11-b",
    // Entry closes name their target in the id and the default comment.
    "L 100 @0:100->1:99 pnl=-100 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | L 100 @2:100->3:100.5 pnl=50 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | L 100 @24:100->25:99 pnl=-100 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | L 100 @26:100->27:100.5 pnl=50 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | pos=0",
    "L 100 @1:100->2:99 pnl=-100 id='X' c='' cause=1 | L 100 @3:100->4:100.5 pnl=50 id='X' c='' cause=1 | L 100 @25:100->26:99 pnl=-100 id='X' c='' cause=1 | L 100 @27:100->28:100.5 pnl=50 id='X' c='' cause=1 | pos=0"};

const Expected kIntradayPath{
    "MG12-a",
    // Daily loss uses the reason for the closed trade only.
    "L 100 @0:100->24:85 pnl=-1500 id='Close Position (Max intraday Loss)' c='Close Position (Max intraday Loss)' cause=4 | L 100 @48:95->49:95 pnl=0 id='' c='' cause=6 | pos=100",
    // expectation corrected: exit at 85, pos=100 -> pos=300, because the kernel's limits are tested at the
    // open, at the close and behind fills, not at a low the bar recovers from (docs/pages/native-engine.md, "Risk limits").
    "pos=300"};

const Expected kIntradayOpen{
    "MG12-b",
    // re-pinned without a reading: flat -> L2 at 79, because its limit stays queued.
    // Daily loss uses the reason for the closed trade only.
    "L 100 @0:100->25:88 pnl=-1200 id='Close Position (Max intraday Loss)' c='Close Position (Max intraday Loss)' cause=4 | L 100 @48:79->49:79 pnl=0 id='' c='' cause=6 | pos=100",
    "L 100 @1:100->26:88 pnl=-1200 id='__kernel_risk__' c='Risk limit' cause=4 | pos=100"};

const Expected kFillCap{
    "MG13",
    // The fill cap names its reason. The later entry close names its target.
    "L 1 @0:100->2:101 pnl=1 id='Close Position (Max number of filled orders in one day)' c='Close Position (Max number of filled orders in one day)' cause=5 | L 1 @1:101->2:101 pnl=0 id='Close Position (Max number of filled orders in one day)' c='Close Position (Max number of filled orders in one day)' cause=5 | L 1 @24:101->25:101 pnl=0 id='Close entry(s) order L' c='Close entry(s) order L' cause=1 | pos=0",
    // The kernel closes behind the fill that reached its cap, at that fill's price and
    // time, the close of bar 1 (docs/pages/native-engine.md, "Risk limits").
    "L 1 @1:100->2:101 pnl=1 id='__kernel_risk__' c='Risk limit' cause=4 | L 1 @2:101->2:101 pnl=0 id='__kernel_risk__' c='Risk limit' cause=4 | L 1 @25:101->26:101 pnl=0 id='X' c='' cause=1 | pos=0"};

// The continuous-session fill cap uses the measured loss cap's day; its own boundary is unmeasured.
const Expected kFillCapChartDay{
    "MG14",
    // expectation corrected: missing second c field -> fill-cap reason, because
    // both lots carry the same closing order's comment (rules :87, :237).
    "L 1 @0:100->2:100 pnl=0 id='Close Position (Max number of filled orders in one day)' c='Close Position (Max number of filled orders in one day)' cause=5 | "
    "L 1 @1:100->2:100 pnl=0 id='Close Position (Max number of filled orders in one day)' c='Close Position (Max number of filled orders in one day)' cause=5 | "
    "L 1 @24:100->25:100 pnl=0 id='' c='' cause=6 | pos=1",
    // The kernel closes behind the fill that reached its cap, at that fill's price and
    // time, the close of bar 1 (docs/pages/native-engine.md, "Risk limits").
    "L 1 @1:100->2:100 pnl=0 id='__kernel_risk__' c='Risk limit' cause=4 | L 1 @2:100->2:100 pnl=0 id='__kernel_risk__' c='Risk limit' cause=4 | pos=1"};

const Expected kPositionSize{
    "PS",
    "L 2 @0:100->3:100 pnl=0 id='' c='' cause=6 | L 1 @1:100->3:100 pnl=0 id='' c='' cause=6 | pos=3",
    "pos=2"};

} // namespace
